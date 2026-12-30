/*
 * awk.c - entry point for the awk tool.
 *
 * Argument parsing and top-level orchestration only.
 * Implementation is split across awk/awk_parse.c and awk/awk_exec.c.
 */

#include "awk/awk_impl.h"

static void print_usage(const char *program_name) {
    rt_write_cstr(2, "Usage: ");
    rt_write_cstr(2, program_name);
    rt_write_line(2, " [-F SEP] [-v VAR=VALUE] [-f PROGRAM_FILE]... ['program'] [file ...]");
}

static int append_program_text(char *buffer, size_t *length, size_t capacity, const char *text) {
    size_t i = 0;

    if (buffer == 0 || length == 0 || text == 0) {
        return -1;
    }

    if (*length > 0U && buffer[*length - 1U] != '\n') {
        if (*length + 2U > capacity) {
            return -1;
        }
        buffer[(*length)++] = '\n';
    }

    while (text[i] != '\0') {
        if (*length + 2U > capacity) {
            return -1;
        }
        buffer[(*length)++] = text[i++];
    }

    buffer[*length] = '\0';
    return 0;
}

static int append_program_file(char *buffer, size_t *length, size_t capacity, const char *path) {
    int fd;
    int should_close;
    char chunk[1024];
    long bytes_read;

    if (tool_open_input(path, &fd, &should_close) != 0) {
        return -1;
    }

    if (*length > 0U && buffer[*length - 1U] != '\n') {
        if (*length + 2U > capacity) {
            tool_close_input(fd, should_close);
            return -1;
        }
        buffer[(*length)++] = '\n';
        buffer[*length] = '\0';
    }

    while ((bytes_read = platform_read(fd, chunk, sizeof(chunk))) > 0) {
        size_t offset = 0U;

        while (offset < (size_t)bytes_read) {
            if (chunk[offset] == '\0' || *length + 2U > capacity) {
                tool_close_input(fd, should_close);
                return -1;
            }
            buffer[(*length)++] = chunk[offset++];
        }
        buffer[*length] = '\0';
    }

    tool_close_input(fd, should_close);
    return bytes_read < 0 ? -1 : 0;
}

static int assign_option(AwkState *state, const char *name, const char *text) {
    size_t capacity = rt_strlen(text) + 1U;
    char *decoded = rt_malloc(capacity);
    size_t length;
    int result = -1;

    if (!decoded) return -1;
    if (tool_parse_escaped_string(text, decoded, capacity, &length) == 0 && rt_strlen(decoded) == length) {
        AwkText value = {decoded, length};
        result = awk_assign_variable(state, name, value, 1);
    }
    rt_free(decoded);
    return result;
}

static int parse_v_assignment(const char *text, AwkState *state) {
    char name[AWK_MAX_TEXT];
    size_t split = 0U;

    if (text == 0) {
        return -1;
    }

    while (text[split] != '\0' && text[split] != '=') {
        if ((split == 0U && !tool_ascii_is_identifier_start(text[split])) ||
            (split > 0U && !tool_ascii_is_identifier_char(text[split])) ||
            split + 1U >= sizeof(name)) {
            return -1;
        }
        name[split] = text[split];
        split += 1U;
    }

    if (split == 0U || text[split] != '=') {
        return -1;
    }
    name[split] = '\0';

    return assign_option(state, name, text + split + 1U);
}

static int run_awk(int argc, char **argv, AwkState *state) {
    AwkProgram program;
    char program_text[AWK_PROGRAM_CAPACITY];
    size_t program_length = 0U;
    int argi = 1;
    int have_script_file = 0;
    int i;
    int exit_code = 0;

    program_text[0] = '\0';

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *value = 0;

        if (rt_strcmp(argv[argi], "--") == 0) {
            argi += 1;
            break;
        }
        if (rt_strcmp(argv[argi], "-h") == 0 || rt_strcmp(argv[argi], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (rt_strcmp(argv[argi], "-F") == 0 || (argv[argi][1] == 'F' && argv[argi][2] != '\0')) {
            value = (rt_strcmp(argv[argi], "-F") == 0) ? ((argi + 1 < argc) ? argv[argi + 1] : 0) : argv[argi] + 2;
            if (value == 0 || assign_option(state, "FS", value) != 0) {
                tool_write_error("awk", "invalid field separator", 0);
                print_usage(argv[0]);
                return 1;
            }
            argi += (rt_strcmp(argv[argi], "-F") == 0) ? 2 : 1;
            continue;
        }
        if (rt_strcmp(argv[argi], "-v") == 0 || (argv[argi][1] == 'v' && argv[argi][2] != '\0')) {
            value = (rt_strcmp(argv[argi], "-v") == 0) ? ((argi + 1 < argc) ? argv[argi + 1] : 0) : argv[argi] + 2;
            if (value == 0 || parse_v_assignment(value, state) != 0) {
                tool_write_error("awk", "invalid -v assignment: ", value != 0 ? value : "");
                print_usage(argv[0]);
                return 1;
            }
            argi += (rt_strcmp(argv[argi], "-v") == 0) ? 2 : 1;
            continue;
        }
        if (rt_strcmp(argv[argi], "-f") == 0 || (argv[argi][1] == 'f' && argv[argi][2] != '\0')) {
            value = (rt_strcmp(argv[argi], "-f") == 0) ? ((argi + 1 < argc) ? argv[argi + 1] : 0) : argv[argi] + 2;
            if (value == 0 || append_program_file(program_text, &program_length, sizeof(program_text), value) != 0) {
                tool_write_error("awk", "cannot read program file ", value != 0 ? value : "");
                return 1;
            }
            have_script_file = 1;
            argi += (rt_strcmp(argv[argi], "-f") == 0) ? 2 : 1;
            continue;
        }
        break;
    }

    if (!have_script_file) {
        if (argi >= argc || append_program_text(program_text, &program_length, sizeof(program_text), argv[argi]) != 0) {
            print_usage(argv[0]);
            return 1;
        }
        argi += 1;
    }

    if (program_text[0] == '\0' || parse_program(program_text, &program) != 0) {
        tool_write_error("awk", "invalid or unsupported program", 0);
        return 1;
    }

    state->argc = (unsigned long long)(argc - argi + 1);
    if (execute_clauses(&program, AWK_CLAUSE_BEGIN, state) != 0) return 1;
    if (!program.reads_input) goto flush;

    i = argi;
    do {
        const char *path = i < argc ? argv[i] : "-";
        int fd, should_close, result;
        if (tool_open_input(path, &fd, &should_close) != 0) {
            tool_write_error("awk", "cannot open ", path);
            exit_code = 1;
            continue;
        }
        state->filename = path;
        state->fnr = 0ULL;
        result = awk_stream(fd, &program, state);
        tool_close_input(fd, should_close);
        if (result != 0) return 1;
    } while (++i < argc);
    if (execute_clauses(&program, AWK_CLAUSE_END, state) != 0) return 1;
flush:
    if (tool_output_buffer_flush(&state->output) != 0) {
        tool_write_error("awk", "write error", 0);
        return 1;
    }
    return exit_code;
}

int main(int argc, char **argv) {
    AwkState state;
    int exit_code = 1;
    if (init_state(&state) != 0) {
        tool_write_error("awk", "cannot initialize state", 0);
    } else {
        exit_code = run_awk(argc, argv, &state);
    }
    free_state(&state);
    return exit_code;
}
