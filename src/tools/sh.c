#include "sh/shell_shared.h"

int shell_should_exit, shell_exit_status, shell_last_status;
int sh_interactive, sh_errexit, sh_nounset, sh_flow, sh_loops, sh_calls, sh_tested, sh_last_pid, sh_pid;
char shell_tool_dir[SH_MAX_LINE];
char **shell_history;
size_t shell_history_count;
ShAlias *shell_aliases;
size_t shell_alias_count;
ShFunction *shell_functions;
size_t shell_function_count;
ShCommand sh_positional;
const char *sh_zero;
static ShVar *variables;
static unsigned int depth;

char *sh_copy(const char *s, size_t n) {
    char *copy = rt_malloc(n + 1U);
    if (copy) {
        memcpy(copy, s, n);
        copy[n] = 0;
    }
    return copy;
}

int sh_arg(ShCommand *cmd, const char *s) {
    if ((size_t)cmd->argc >= cmd->capacity) {
        size_t capacity = cmd->capacity ? cmd->capacity * 2U : 8U;
        if (capacity > 0x7fffffffU) return -1;
        char **args = rt_realloc_array(cmd->argv, capacity + 1U, sizeof(*args));
        if (!args) return -1;
        cmd->argv = args;
        cmd->capacity = capacity;
    }
    char *copy = sh_copy(s, rt_strlen(s));
    if (!copy) return -1;
    cmd->argv[cmd->argc++] = copy;
    cmd->argv[cmd->argc] = 0;
    return 0;
}

void sh_free_args(ShCommand *cmd) {
    for (int i = 0; i < cmd->argc; ++i) rt_free(cmd->argv[i]);
    rt_free(cmd->argv);
    *cmd = (ShCommand){0};
}

int sh_set_shell_positionals_from_argv(int argc, char *const *argv, int start) {
    ShCommand args = {0};
    for (int i = start; i < argc; ++i) {
        if (sh_arg(&args, argv[i])) {
            sh_free_args(&args);
            rt_write_line(2, "sh: out of memory");
            return 1;
        }
    }
    sh_free_args(&sh_positional);
    sh_positional = args;
    return 0;
}

int sh_shift_shell_positionals(unsigned int count) {
    if (count > (unsigned int)sh_positional.argc) {
        rt_write_line(2, "sh: shift count exceeds argument count");
        return 1;
    }
    if (count) {
        for (unsigned int i = 0; i < count; ++i) rt_free(sh_positional.argv[i]);
        sh_positional.argc -= (int)count;
        memmove(sh_positional.argv, sh_positional.argv + count,
                ((size_t)sh_positional.argc + 1U) * sizeof(char *));
    }
    return 0;
}

int sh_is_name_start_char(char ch) { return tool_ascii_is_identifier_start(ch); }
int sh_is_name_char(char ch) { return tool_ascii_is_identifier_char(ch); }
int sh_contains_slash(const char *text) { return tool_contains_char(text, '/'); }

static ShVar **variable_slot(const char *name) {
    ShVar **slot = &variables;
    while (*slot && rt_strcmp((*slot)->name, name)) slot = &(*slot)->next;
    return slot;
}

const char *sh_value(const char *name) {
    ShVar *v = *variable_slot(name);
    return v ? v->value : platform_getenv(name);
}

int sh_exported(const char *name) {
    ShVar *v = *variable_slot(name);
    return v ? v->exported : platform_getenv(name) != 0;
}

/* Materialize exports only in the child. Reassignments in a loop must not
   consume a new platform environment slot on every iteration. */
int sh_apply_environment(void) {
    for (ShVar *v = variables; v; v = v->next)
        if (v->exported && platform_setenv(v->name, v->value, 1)) return -1;
    return 0;
}

int sh_assign(const char *name, const char *value, int exported) {
    ShVar *v = *variable_slot(name);
    char *copy = sh_copy(value, rt_strlen(value));
    if (!copy) return -1;
    if (!v) {
        size_t length = rt_strlen(name) + 1U;
        v = rt_malloc(sizeof(*v) + length);
        if (!v) { rt_free(copy); return -1; }
        v->next = variables;
        v->name = (char *)(v + 1);
        memcpy(v->name, name, length);
        v->exported = platform_getenv(name) != 0;
        variables = v;
    } else rt_free(v->value);
    v->value = copy;
    v->exported |= exported;
    return 0;
}

int sh_unset(const char *name) {
    ShVar **slot = variable_slot(name);
    if (*slot) {
        ShVar *v = *slot;
        *slot = v->next;
        rt_free(v->value);
        rt_free(v);
    }
    return platform_getenv(name) ? platform_unsetenv(name) : 0;
}

void sh_add_history_entry(const char *line) {
    static size_t capacity;
    if (!*line || (shell_history_count && !rt_strcmp(shell_history[shell_history_count - 1U], line))) return;
    if (shell_history_count == capacity) {
        size_t next = capacity ? capacity * 2U : 64U;
        char **items = rt_realloc_array(shell_history, next, sizeof(*items));
        if (!items) goto error;
        shell_history = items;
        capacity = next;
    }
    char *copy = sh_copy(line, rt_strlen(line));
    if (!copy) goto error;
    shell_history[shell_history_count++] = copy;
    return;
error:
    rt_write_line(2, "sh: cannot save history");
}

const char *sh_lookup_shell_alias(const char *name) {
    for (size_t i = 0; i < shell_alias_count; ++i)
        if (!rt_strcmp(shell_aliases[i].name, name)) return shell_aliases[i].value;
    return 0;
}

int sh_set_shell_alias(const char *assignment) {
    size_t n = 0;
    while (assignment[n] && assignment[n] != '=') ++n;
    if (!n || !assignment[n]) return -1;
    char *copy = sh_copy(assignment, rt_strlen(assignment));
    if (!copy) return -1;
    copy[n] = 0;
    size_t i = 0;
    while (i < shell_alias_count && rt_strcmp(shell_aliases[i].name, copy)) ++i;
    if (i == shell_alias_count) {
        ShAlias *items = rt_realloc_array(shell_aliases, i + 1U, sizeof(*items));
        if (!items) { rt_free(copy); return -1; }
        shell_aliases = items;
        ++shell_alias_count;
    } else rt_free(shell_aliases[i].name);
    shell_aliases[i] = (ShAlias){copy, copy + n + 1U};
    return 0;
}

ShNode *sh_lookup_shell_function(const char *name) {
    for (size_t i = 0; i < shell_function_count; ++i)
        if (!rt_strcmp(shell_functions[i].name, name)) return shell_functions[i].body;
    return 0;
}

/* Functions retain the parsed program, not a truncated copy of its source. */
int sh_define(ShNode *node) {
    size_t i = 0;
    while (i < shell_function_count && rt_strcmp(shell_functions[i].name, node->name)) ++i;
    if (i == shell_function_count) {
        ShFunction *items = rt_realloc_array(shell_functions, i + 1U, sizeof(*items));
        if (!items) return -1;
        shell_functions = items;
        ++shell_function_count;
    } else sh_release(shell_functions[i].body->owner);
    ++node->owner->refs;
    shell_functions[i] = (ShFunction){node->name, node->body};
    return 0;
}

int sh_call(ShNode *body, const ShCommand *cmd) {
    if (depth >= SH_MAX_DEPTH) {
        rt_write_line(2, "sh: call depth exceeded");
        return 2;
    }
    ShCommand saved = sh_positional;
    sh_positional = (ShCommand){0};
    int status = sh_set_shell_positionals_from_argv(cmd->argc, cmd->argv, body ? 1 : 2);
    if (!status) {
        ++sh_calls;
        ++depth;
        if (body) {
            ++body->owner->refs;
            status = sh_run_list(body);
            sh_release(body->owner);
        } else status = sh_source(cmd->argv[1]);
        --depth;
        --sh_calls;
        if (sh_flow == SH_RETURN) sh_flow = SH_NORMAL;
    }
    sh_free_args(&sh_positional);
    sh_positional = saved;
    return status;
}

int sh_resolve_shell_command_path(const char *name, char *buffer, size_t size) {
    if (!*name) return -1;
    if (sh_contains_slash(name)) {
        if (rt_strlen(name) >= size || platform_path_access(name, PLATFORM_ACCESS_EXECUTE)) return -1;
        rt_copy_string(buffer, size, name);
        return 0;
    }
    if (*shell_tool_dir && !tool_join_path(shell_tool_dir, name, buffer, size) &&
        !platform_path_access(buffer, PLATFORM_ACCESS_EXECUTE)) return 0;
    const char *path = sh_value("PATH");
    if (!path) path = "/bin:/usr/bin:/usr/local/bin";
    for (;;) {
        const char *end = path;
        while (*end && *end != ':') ++end;
        size_t n = (size_t)(end - path);
        if (n + rt_strlen(name) + 3U <= size) {
            if (n) memcpy(buffer, path, n);
            else buffer[n++] = '.';
            buffer[n++] = '/';
            rt_copy_string(buffer + n, size - n, name);
            if (!platform_path_access(buffer, PLATFORM_ACCESS_EXECUTE)) return 0;
        }
        if (!*end) return -1;
        path = end + 1;
    }
}

int sh_read_line_from_fd(int fd, char *buffer, size_t size, int *eof) {
    size_t n = 0;
    *eof = 0;
    for (;;) {
        char ch;
        long got = platform_read(fd, &ch, 1);
        if (got < 0) return -1;
        if (!got) { *eof = !n; break; }
        if (ch == '\n') break;
        if (!ch || n + 1U >= size) return -1;
        if (ch != '\r') buffer[n++] = ch;
    }
    buffer[n] = 0;
    return 0;
}

int sh_line_ends_with_continuation(const char *line) {
    size_t n = rt_strlen(line), i = n;
    while (i && line[i - 1U] == '\\') --i;
    return (int)((n - i) & 1U);
}

int sh_append_continuation_line(char *line, size_t size, const char *next) {
    size_t n = rt_strlen(line), m = rt_strlen(next);
    if (!n || n + m > size) return -1;
    memcpy(line + n - 1U, next, m + 1U);
    return 0;
}

void sh_release(ShProgram *program) {
    if (!--program->refs) {
        rt_arena_destroy(&program->arena);
        rt_free(program);
    }
}

static int run_text(const char *text, int partial) {
    static ShProgram *input_program;
    ShProgram *program = partial ? input_program : 0;
    if (program) input_program = 0;
    else {
        program = rt_malloc(sizeof(*program));
        if (program) rt_arena_init(&program->arena, partial ? 4096 : 32768);
    }
    if (!program || depth >= SH_MAX_DEPTH) {
        if (program) rt_arena_destroy(&program->arena);
        rt_free(program);
        rt_write_line(2, "sh: out of memory or nesting too deep");
        return 2;
    }
    program->refs = 1;
    ++depth;
    int status = sh_parse(program, text);
    if (!status) status = program->root ? sh_run_list(program->root) : shell_last_status;
    else if (status == -2 && partial) status = -1;
    else {
        rt_write_line(2, status == -2 ? "sh: unexpected end of input" : "sh: syntax error");
        status = 2;
    }
    --depth;
    if (partial && program->refs == 1U && !input_program) {
        rt_arena_reset(&program->arena);
        input_program = program;
    } else sh_release(program);
    return status;
}

int sh_run_text(const char *text) { return run_text(text, 0); }

int sh_source(const char *path) {
    ToolByteBuffer source = {0};
    if (tool_read_all_input_report(path, &source.data, &source.size, "sh")) return 1;
    source.capacity = source.size;
    int status = 2;
    if (tool_byte_buffer_terminate(&source) || rt_strlen((char *)source.data) != source.size)
        rt_write_line(2, "sh: invalid script or out of memory");
    else status = sh_run_text((char *)source.data);
    tool_byte_buffer_free(&source);
    return status;
}

/* Do not read ahead on stdin: commands in the script may consume it too. */
static int input_command(char *first) {
    ToolByteBuffer text = {0};
    int status = 2;
    if (first && (tool_byte_buffer_append_cstr(&text, first) || tool_byte_buffer_append_char(&text, '\n'))) goto error;
    for (;;) {
        int eof = 0;
        if (!first) {
            size_t start = text.size;
            for (;;) {
                char ch;
                long got = platform_read(0, &ch, 1U);
                if (got < 0) goto error;
                if (!got) { eof = 1; break; }
                if (!ch || tool_byte_buffer_append_char(&text, ch)) goto error;
                if (ch == '\n') break;
            }
            if (eof && !text.size) { status = -1; break; }
            if (tool_byte_buffer_terminate(&text)) goto error;
            if (!eof) text.data[text.size - 1U] = 0;
            if (text.size > start) sh_add_history_entry((char *)text.data + start);
            if (!eof) text.data[text.size - 1U] = '\n';
        }
        first = 0;
        if (tool_byte_buffer_terminate(&text)) goto error;
        status = run_text((char *)text.data, !eof);
        if (status >= 0) break;
    }
    tool_byte_buffer_free(&text);
    return status;
error:
    tool_byte_buffer_free(&text);
    rt_write_line(2, "sh: input error");
    shell_should_exit = 1;
    return shell_exit_status = 2;
}

int main(int argc, char **argv) {
    int i = 1, status = 0;
    sh_pid = platform_get_process_id();
    sh_zero = argc ? argv[0] : "sh";
    if (sh_contains_slash(sh_zero)) {
        if (*sh_zero == '/') rt_copy_string(shell_tool_dir, sizeof(shell_tool_dir), sh_zero);
        else {
            char cwd[SH_MAX_LINE];
            if (platform_get_current_directory(cwd, sizeof(cwd)) ||
                tool_join_path(cwd, sh_zero, shell_tool_dir, sizeof(shell_tool_dir))) return 1;
        }
        size_t n = (size_t)(tool_base_name(shell_tool_dir) - shell_tool_dir);
        shell_tool_dir[n > 1U ? n - 1U : n] = 0;
    }
    if (sh_assign("IFS", " \t\n", 0)) return 1;
    const char *command = 0;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--interactive")) arg = "-i";
        int option = sh_options(arg, 1);
        if (option == 2) return 2;
        if (option == 1) {
            if (i == argc) { rt_write_line(2, "sh: -c requires a command"); return 2; }
            command = argv[i++];
            break;
        }
    }
    int script = i < argc;
    if (script) sh_zero = argv[i++];
    if (sh_set_shell_positionals_from_argv(argc, argv, i)) return 1;
    if (command) status = sh_run_text(command);
    else if (script && rt_strcmp(sh_zero, "-")) status = sh_source(sh_zero);
    else if (sh_interactive || sh_shell_is_interactive(0)) {
        sh_interactive = 1;
        (void)platform_ignore_signal(2);
        (void)platform_ignore_signal(3);
        status = sh_process_interactive_stream(input_command);
    } else {
        while (!shell_should_exit) {
            int rc = input_command(0);
            if (rc < 0) break;
            status = rc;
        }
    }
    shell_last_status = shell_should_exit ? shell_exit_status : status;
    sh_run_traps(1);
    return shell_should_exit ? shell_exit_status : status;
}
