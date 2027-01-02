#include "shell_shared.h"

ShJob *shell_jobs;
size_t shell_jobs_count;
static int next_job, substitution_status;

ShJob *sh_find_job_by_id(int id) {
    ShJob *last = 0;
    for (size_t i = 0; i < shell_jobs_count; ++i) {
        ShJob *job = &shell_jobs[i];
        if (!job->active) continue;
        if (job->job_id == id) return job;
        if (!last || job->job_id > last->job_id) last = job;
    }
    return id ? 0 : last;
}

static int remember(int *pids, int count, const char *name) {
    size_t i = 0;
    while (i < shell_jobs_count && shell_jobs[i].active) ++i;
    if (i == shell_jobs_count) {
        ShJob *jobs = rt_realloc_array(shell_jobs, i + 1U, sizeof(*jobs));
        if (!jobs) return -1;
        shell_jobs = jobs;
        ++shell_jobs_count;
    }
    ShJob *job = &shell_jobs[i];
    *job = (ShJob){0};
    job->command = sh_copy(name, rt_strlen(name));
    if (!job->command) return -1;
    job->active = 1;
    job->job_id = ++next_job;
    job->pid_count = count;
    job->pids = pids;
    job->statuses = pids + count;
    for (int k = 0; k < count; ++k) job->statuses[k] = -1;
    sh_last_pid = pids[count - 1];
    return 0;
}

/* Reap finished children without discarding the status needed by wait. */
void sh_poll_jobs(void) {
    for (size_t i = 0; i < shell_jobs_count; ++i) {
        ShJob *job = &shell_jobs[i];
        if (!job->active) continue;
        for (int k = 0; k < job->pid_count; ++k) {
            int done, status;
            if (job->statuses[k] < 0 && !platform_poll_process_exit(job->pids[k], &done, &status) && done)
                job->statuses[k] = status;
        }
    }
}

int sh_wait_job(ShJob *job) {
    int status = 0;
    for (int i = 0; i < job->pid_count; ++i) {
        status = job->statuses[i];
        if (status < 0 && platform_wait_process(job->pids[i], &status)) {
            rt_write_line(2, "sh: wait failed");
            status = 127;
        }
    }
    rt_free(job->pids);
    rt_free(job->command);
    *job = (ShJob){0};
    return status;
}

static void child_init(void) {
    if (sh_interactive) {
        platform_set_signal_handler(2, 0);
        platform_set_signal_handler(3, 0);
    }
    sh_interactive = 0;
    shell_jobs_count = 0;
    shell_jobs = 0;
    sh_last_pid = 0;
    sh_reset_traps();
}

static void child_exit(int status) {
    shell_last_status = shell_should_exit ? shell_exit_status : status;
    sh_run_traps(1);
    platform_exit_child(shell_should_exit ? shell_exit_status : status);
}

int sh_capture(const char *text, ToolByteBuffer *out) {
    int pipe[2];
    if (platform_create_pipe(pipe)) return -1;
    int pid = platform_fork_process();
    if (!pid) {
        platform_close(pipe[0]);
        if (platform_replace_fd(pipe[1], 1) < 0) platform_exit_child(1);
        platform_close(pipe[1]);
        child_init();
        child_exit(sh_run_text(text));
    }
    platform_close(pipe[1]);
    int error = pid < 0;
    while (!error) {
        char chunk[4096];
        long n = platform_read(pipe[0], chunk, sizeof(chunk));
        if (!n) break;
        if (n < 0 || tool_byte_buffer_append(out, chunk, (size_t)n)) error = 1;
    }
    platform_close(pipe[0]);
    if (pid < 0 || platform_wait_process(pid, &substitution_status) || error) return -1;
    while (out->size && out->data[out->size - 1U] == '\n') --out->size;
    if (tool_byte_buffer_terminate(out) || rt_strlen((char *)out->data) != out->size) return -1;
    return 0;
}

static int here_input(const char *text) {
    size_t length = rt_strlen(text);
    /* A fresh pipe can accept up to the POSIX minimum PIPE_BUF before
       the reader starts. Larger documents must not block their writer. */
    if (length <= 512U) {
        int pipe[2];
        if (platform_create_pipe(pipe)) return -1;
        int error = rt_write_all(pipe[1], text, length);
        platform_close(pipe[1]);
        if (!error) return pipe[0];
        platform_close(pipe[0]);
        return -1;
    }
    char path[SH_MAX_LINE];
    int fd = platform_create_temp_file(path, sizeof(path), SH_HEREDOC_PREFIX, 0600);
    if (fd < 0) return -1;
    int error = rt_write_all(fd, text, length);
    int input = error ? -1 : platform_open_read(path);
    platform_close(fd);
    if (platform_remove_file(path)) {
        if (input >= 0) platform_close(input);
        return -1;
    }
    return input;
}

static int redirect(ShWord *w, const char *path, int *direct) {
    if (w->type == SH_DUP) {
        if (!rt_strcmp(path, "-")) return platform_close(w->fd);
        if (path[0] < '0' || path[0] > '2' || path[1]) return -1;
        return platform_replace_fd(path[0] - '0', w->fd) < 0 ? -1 : 0;
    }
    int fd = w->type == SH_HERE ? here_input(path) :
             w->type == SH_IN ? platform_open_read(path) :
             w->type == SH_APPEND ? platform_open_append(path, 0666U) : platform_open_write_mode(path, 0666U, 1);
    if (fd < 0) return -1;
    if (direct) {
        *direct = fd;
        return 0;
    }
    if (fd == w->fd) return 0;
    int error = platform_replace_fd(fd, w->fd) < 0;
    platform_close(fd);
    return error ? -1 : 0;
}

static int redirects(ShWord *words, int *saved, int *direct) {
    for (ShWord *w = words; w; w = w->next) {
        if (w->type == SH_WORD) continue;
        /* A sole stdout redirect for an output builtin needs no save/dup/restore.
           Still open the target anew on every invocation, including appends. */
        if (direct && w->fd == 1 && (w->type == SH_OUT || w->type == SH_APPEND)) {
            ShWord *rest = w->next;
            while (rest && rest->type == SH_WORD) rest = rest->next;
            if (rest) direct = 0;
        } else direct = 0;
        if (!direct && saved && saved[w->fd] == -1) {
            int copy = platform_save_fd(w->fd);
            if (copy < 0) return -1;
            saved[w->fd] = copy;
        }
        ShCommand path = {0};
        int error;
        if (w->type == SH_HERE) {
            if (!w->here) return -1;
            error = *w->text == '\'' || *w->text == '"' ? sh_arg(&path, w->here) : sh_expand(&path, w->here, SH_DOCUMENT);
        } else error = sh_expand(&path, w->text, SH_SCALAR);
        if (!error) error = redirect(w, path.argv[0], direct);
        sh_free_args(&path);
        if (error) return -1;
    }
    return 0;
}

static int tested(ShNode *node) {
    ++sh_tested;
    int status = sh_run_list(node);
    --sh_tested;
    return status;
}

static int loop(ShNode *node) {
    ShCommand values = {0};
    int status = 0;
    if (node->type == SH_FOR) {
        if (!node->condition) {
            if (sh_expand(&values, "\"$@\"", SH_FIELDS)) goto error;
        } else for (ShWord *w = node->condition->words; w; w = w->next)
            if (sh_expand(&values, w->text, SH_FIELDS)) goto error;
    }
    ++sh_loops;
    for (int i = 0; !shell_should_exit && !sh_flow;) {
        if (node->type == SH_WHILE) {
            if (tested(node->condition) || shell_should_exit || sh_flow) break;
        } else {
            if (i == values.argc) break;
            if (sh_assign(node->name, values.argv[i++], 0)) { --sh_loops; goto error; }
        }
        status = sh_run_list(node->body);
        if (sh_flow == SH_CONTINUE) sh_flow = SH_NORMAL;
    }
    if (sh_flow == SH_BREAK) sh_flow = SH_NORMAL;
    --sh_loops;
    sh_free_args(&values);
    return status;
error:
    rt_write_line(2, "sh: loop expansion failed");
    sh_free_args(&values);
    return 2;
}

static int run_case(ShNode *node) {
    ShCommand key = {0};
    int status = sh_expand(&key, node->name, SH_SCALAR);
    for (ShNode *arm = node->body; !status && arm; arm = arm->next) {
        for (ShWord *word = arm->words; word; word = word->next) {
            ShCommand pattern = {0};
            status = sh_expand(&pattern, word->text, SH_PATTERN);
            int matched = !status && sh_match(pattern.argv[0], key.argv[0]);
            sh_free_args(&pattern);
            if (matched) {
                sh_free_args(&key);
                return sh_run_list(arm->body);
            }
            if (status) break;
        }
    }
    sh_free_args(&key);
    if (status) rt_write_line(2, "sh: case expansion failed");
    return status ? 2 : 0;
}

static int compound(ShNode *node) {
    switch (node->type) {
        case SH_DEFINE:
            if (!sh_define(node)) return 0;
            rt_write_line(2, "sh: cannot store function");
            return 1;
        case SH_IF:
            while (node && node->type == SH_IF) {
                int status = tested(node->condition);
                if (shell_should_exit || sh_flow) return status;
                if (!status) return sh_run_list(node->body);
                if (!node->other || node->other->type != SH_IF || node->other->next) return sh_run_list(node->other);
                node = node->other;
            }
            return 0;
        case SH_WHILE: case SH_FOR: return loop(node);
        case SH_CASE: return run_case(node);
        default: return sh_run_list(node->body);
    }
}

static int assignment(const char *text) {
    if (!sh_is_name_start_char(*text)) return 0;
    while (sh_is_name_char(*text)) ++text;
    return *text == '=';
}

typedef struct {
    char *name, *value;
    int exported;
} SavedVar;

static int assign_words(ShCommand *words, int exported, SavedVar *saved) {
    for (int i = 0; i < words->argc; ++i) {
        char *key = words->argv[i], *p = key;
        while (*p != '=') ++p;
        *p = 0;
        if (saved) {
            const char *old = sh_value(key);
            if (old && !(saved[i].value = sh_copy(old, rt_strlen(old)))) return -1;
            saved[i].exported = sh_exported(key);
            saved[i].name = key;
        }
        ShCommand value = {0};
        int error = sh_expand(&value, p + 1, SH_SCALAR) || sh_assign(key, value.argv[0], exported);
        sh_free_args(&value);
        if (error) return -1;
    }
    return 0;
}

static int arguments(ShNode *node, ShCommand *args, ShCommand *env) {
    for (ShWord *w = node->words; w; w = w->next) {
        if (w->type != SH_WORD) continue;
        if (!args->argc && assignment(w->text)) {
            if (sh_arg(env, w->text)) return -1;
            continue;
        }
        const char *alias = !args->argc ? sh_lookup_shell_alias(w->text) : 0;
        if (alias) {
            ShProgram parsed = {0};
            rt_arena_init(&parsed.arena, 1024);
            int error = sh_parse(&parsed, alias);
            ShNode *a = parsed.root;
            if (error || !a || a->next || a->pipe || a->type != SH_SIMPLE) error = 1;
            else for (ShWord *part = a->words; part; part = part->next) {
                if (part->type != SH_WORD || sh_expand(args, part->text, SH_FIELDS)) { error = 1; break; }
            }
            rt_arena_destroy(&parsed.arena);
            if (error) return -1;
        } else {
            int scalar = args->argc && !rt_strcmp(args->argv[0], "export") && assignment(w->text);
            if (sh_expand(args, w->text, scalar ? SH_SCALAR : SH_FIELDS)) return -1;
        }
    }
    return 0;
}

static int external(char **argv) {
    char path[SH_MAX_LINE];
    char *name = argv[0];
    if (sh_resolve_shell_command_path(name, path, sizeof(path))) {
        tool_write_error("sh", "failed to execute ", name);
        return 127;
    }
    if (sh_apply_environment()) {
        rt_write_line(2, "sh: cannot export environment");
        return 126;
    }
    if (sh_interactive) {
        platform_set_signal_handler(2, 0);
        platform_set_signal_handler(3, 0);
    }
    argv[0] = path;
    platform_exec_process(argv);
    argv[0] = name;
    if (sh_interactive) {
        platform_ignore_signal(2);
        platform_ignore_signal(3);
    }
    tool_write_error("sh", "failed to execute ", path);
    return 126;
}

static int run_stage(ShNode *node, ShCommand *cmd, ShCommand *env, ToolBuiltin id, int child) {
    int saved[3] = {-1, -1, -1};
    SavedVar *restore = 0;
    if (!child && cmd->argc && env->argc) {
        restore = rt_malloc_array((size_t)env->argc, sizeof(*restore));
        if (!restore) { rt_write_line(2, "sh: out of memory"); return 1; }
        rt_memset(restore, 0, (size_t)env->argc * sizeof(*restore));
    }
    int status = 0, output_fd = 1;
    int keep_redirects = 0;
    int direct = !child && !env->argc && cmd->argc &&
                 (id == TOOL_BUILTIN_PRINTF || id == TOOL_BUILTIN_ECHO ||
                  id == TOOL_BUILTIN_CAT || id == TOOL_BUILTIN_WC) &&
                 !sh_lookup_shell_function(cmd->argv[0]);
    if (redirects(node->words, child ? 0 : saved, direct ? &output_fd : 0)) {
        rt_write_line(2, "sh: redirection failed");
        status = 1;
    } else if (node->type != SH_SIMPLE) status = compound(node);
    else if (assign_words(env, cmd->argc != 0, restore)) {
        rt_write_line(2, "sh: assignment failed");
        status = 1;
    } else if (!cmd->argc) status = substitution_status;
    else {
        ShNode *body = sh_lookup_shell_function(cmd->argv[0]);
        if (body) status = sh_call(body, cmd);
        else if (id == TOOL_BUILTIN_EXEC) {
            char **args = cmd->argv + 1;
            if (*args && !rt_strcmp(*args, "--")) ++args;
            if (!*args) keep_redirects = 1;
            else {
                status = external(args);
                if (!sh_interactive) {
                    shell_should_exit = 1;
                    shell_exit_status = status;
                }
            }
        } else if (id != TOOL_BUILTIN_NONE) status = sh_builtin(cmd, id, output_fd);
        else status = external(cmd->argv);
    }
    if (output_fd >= 0 && output_fd != 1 && platform_close(output_fd)) {
        rt_write_line(2, "sh: cannot close redirected output");
        status = 1;
    }
    if (restore) {
        for (int i = env->argc - 1; i >= 0; --i) {
            SavedVar *v = restore + i;
            if (!v->name) continue;
            if (sh_unset(v->name) || (v->value && sh_assign(v->name, v->value, v->exported))) {
                rt_write_line(2, "sh: cannot restore environment");
                status = 1;
            }
            rt_free(v->value);
        }
        rt_free(restore);
    }
    for (int i = 0; i < 3; ++i) {
        if (saved[i] < 0) continue;
        if (!keep_redirects && platform_replace_fd(saved[i], i) < 0) {
            rt_write_line(2, "sh: cannot restore descriptor");
            status = 1;
        }
        platform_close(saved[i]);
    }
    return status;
}

static int pipeline(ShNode *first) {
    int count = 0, launched = 0, input = -1, status = 0;
    int background = first->link == SH_BACKGROUND;
    for (ShNode *n = first; n; n = n->pipe) ++count;
    int single, *pids = &single;
    if (count > 1 || background) {
        pids = rt_malloc_array((size_t)count, 2U * sizeof(int));
        if (!pids) { rt_write_line(2, "sh: out of memory"); return 1; }
    }
    for (ShNode *n = first; n; n = n->pipe) {
        ShCommand args = {0}, env = {0};
        int pipe[2] = {-1, -1};
        substitution_status = 0;
        if (n->type == SH_SIMPLE && arguments(n, &args, &env)) {
            rt_write_line(2, "sh: expansion failed");
            status = 2;
            sh_free_args(&args);
            sh_free_args(&env);
            break;
        }
        ToolBuiltin id = sh_resolve_builtin(&args);
        if (count == 1 && !background && n->type != SH_SUB &&
            (!args.argc || id != TOOL_BUILTIN_NONE || sh_lookup_shell_function(args.argv[0]))) {
            status = run_stage(n, &args, &env, id, 0);
        } else if (n->pipe && platform_create_pipe(pipe)) {
            rt_write_line(2, "sh: pipe creation failed");
            status = 1;
        } else {
            int pid = platform_fork_process();
            if (!pid) {
                child_init();
                if (pipe[0] >= 0) platform_close(pipe[0]);
                if (input >= 0) {
                    if (platform_replace_fd(input, 0) < 0) platform_exit_child(126);
                    platform_close(input);
                }
                if (pipe[1] >= 0) {
                    if (platform_replace_fd(pipe[1], 1) < 0) platform_exit_child(126);
                    platform_close(pipe[1]);
                }
                child_exit(run_stage(n, &args, &env, id, 1));
            }
            if (pid < 0) { rt_write_line(2, "sh: cannot start process"); status = 1; }
            else pids[launched++] = pid;
        }
        sh_free_args(&args);
        sh_free_args(&env);
        if (input >= 0) platform_close(input);
        if (pipe[1] >= 0) platform_close(pipe[1]);
        input = pipe[0];
        if (status) break;
    }
    if (input >= 0) platform_close(input);
    if (background && !status) {
        if (!remember(pids, launched, first->words ? first->words->text : "(...)")) return 0;
        rt_write_line(2, "sh: cannot save job");
        status = 1;
    }
    for (int i = 0; i < launched; ++i) {
        int rc;
        if (platform_wait_process(pids[i], &rc)) { rt_write_line(2, "sh: wait failed"); status = 1; }
        else if (!status && i == launched - 1) status = rc;
    }
    if (pids != &single) rt_free(pids);
    return status;
}

int sh_run_list(ShNode *node) {
    int status = 0, run = 1;
    for (; node && !shell_should_exit && !sh_flow; node = node->next) {
        if (run) {
            sh_poll_jobs();
            int conditional = node->negate || node->link == SH_AND || node->link == SH_OR;
            sh_tested += conditional;
            status = pipeline(node);
            sh_tested -= conditional;
            if (node->negate) status = !status;
            shell_last_status = status;
            sh_run_traps(0);
            if (status && sh_errexit && !conditional && !sh_tested && !sh_flow && !shell_should_exit) {
                shell_should_exit = 1;
                shell_exit_status = status;
            }
        }
        run = node->link == SH_AND ? !status : node->link == SH_OR ? status != 0 : 1;
    }
    return status;
}
