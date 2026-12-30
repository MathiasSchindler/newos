#include "shell_shared.h"
#include "tool_echo.h"
#include "tool_printf.h"
#include "tool_test.h"

static char *traps[32];
static volatile int pending[32];
static int handling;

static void caught(int number) {
    if (number > 0 && number < 32) pending[number] = 1;
}

void sh_reset_traps(void) {
    handling = 0;
    for (int i = 0; i < 32; ++i) {
        pending[i] = 0;
        if (i && traps[i] && *traps[i]) platform_set_signal_handler(i, 0);
        traps[i] = 0;
    }
}

void sh_run_traps(int exiting) {
    if (handling) return;
    handling = 1;
    for (int i = exiting ? 0 : 1; i < (exiting ? 1 : 32); ++i) {
        if (i && !pending[i]) continue;
        pending[i] = 0;
        if (!traps[i] || !*traps[i]) continue;
        int status = shell_last_status, leave = shell_should_exit, flow = sh_flow;
        sh_flow = shell_should_exit = 0;
        sh_run_text(traps[i]);
        shell_last_status = status;
        if (!shell_should_exit) shell_should_exit = leave;
        sh_flow = flow;
    }
    handling = 0;
}

static int trap(int argc, char **argv) {
    if (argc < 3) return -1;
    int reset = !rt_strcmp(argv[1], "-");
    for (int i = 2; i < argc; ++i) {
        int sig = 0;
        if (rt_strcmp(argv[i], "EXIT") && platform_parse_signal_name(argv[i], &sig)) return -1;
        if (sig < 0 || sig >= 32) return -1;
        char *copy = reset ? 0 : sh_copy(argv[1], rt_strlen(argv[1]));
        if (!reset && !copy) return -1;
        if (sig && (copy && !*copy ? platform_ignore_signal(sig) :
                    platform_set_signal_handler(sig, reset ? 0 : caught))) {
            rt_free(copy);
            return -1;
        }
        rt_free(traps[sig]);
        traps[sig] = copy;
    }
    return 0;
}

static int stack_limit(int argc, char **argv) {
    if (argc < 2 || argc > 3 || rt_strcmp(argv[1], "-s")) return -1;
    unsigned long long bytes;
    if (argc == 2) {
        if (platform_stack_limit(0, &bytes)) return -1;
        if (bytes == ~0ULL) return rt_write_line(1, "unlimited");
        return rt_write_uint(1, bytes / 1024U) || rt_write_char(1, '\n') ? -1 : 0;
    }
    if (!rt_strcmp(argv[2], "unlimited")) bytes = ~0ULL;
    else {
        if (rt_parse_uint(argv[2], &bytes) || bytes > ~0ULL / 1024U) return -1;
        bytes *= 1024U;
    }
    return platform_stack_limit(1, &bytes);
}

static int wait_jobs(int argc, char **argv) {
    if (argc == 1) {
        for (size_t i = 0; i < shell_jobs_count; ++i)
            if (shell_jobs[i].active) sh_wait_job(&shell_jobs[i]);
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        unsigned long long pid;
        if (rt_parse_uint(argv[i], &pid) || !pid || pid > INT_MAX) return -1;
        ShJob *found = 0;
        for (size_t j = 0; j < shell_jobs_count; ++j) {
            ShJob *job = &shell_jobs[j];
            if (job->active && job->pids[job->pid_count - 1] == (int)pid) found = job;
        }
        if (!found) tool_write_error("sh", "not a child: ", argv[i]);
        status = found ? sh_wait_job(found) : 127;
    }
    return status;
}

static int environment(int argc, char **argv, int unset) {
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        char *name = argv[i], *p = name;
        while (*p && *p != '=') ++p;
        int assigned = *p == '=' && !unset;
        if (assigned) *p = 0;
        int error = !sh_is_name_start_char(*name);
        for (char *q = name; *q; ++q) if (!sh_is_name_char(*q)) error = 1;
        if (!error) {
            const char *value = assigned ? p + 1 : sh_value(name);
            error = unset ? sh_unset(name) : sh_assign(name, value ? value : "", 1);
        }
        if (error) {
            tool_write_error("sh", unset ? "unset: invalid name: " : "export: invalid name: ", name);
            status = 1;
        }
        if (assigned) *p = '=';
    }
    return status;
}

int sh_options(const char *flags, int invocation) {
    int enable = *flags == '-';
    for (++flags; *flags; ++flags) {
        if (*flags == 'e') sh_errexit = enable;
        else if (*flags == 'u') sh_nounset = enable;
        else if (invocation && *flags == 'i') sh_interactive = 1;
        else if (invocation && *flags == 'c' && !flags[1]) return 1;
        else {
            tool_write_error("sh", "unsupported option: ", flags);
            return 2;
        }
    }
    return 0;
}

static int lookup(const char *name) {
    if (tool_is_shell_builtin_name(name) || sh_lookup_shell_alias(name) || sh_lookup_shell_function(name))
        return rt_write_line(1, name) != 0;
    char path[SH_MAX_LINE];
    return sh_resolve_shell_command_path(name, path, sizeof(path)) || rt_write_line(1, path);
}

static int run(ShCommand *cmd, int output_fd) {
    char **argv = cmd->argv;
    int argc = cmd->argc;
    const char *name = argv[0];
    unsigned long long value = 0;
    if (!rt_strcmp(name, ":") || !rt_strcmp(name, "true")) return 0;
    if (!rt_strcmp(name, "false")) return 1;
    if (!rt_strcmp(name, "echo")) return tool_echo(output_fd, argc, argv);
    if (!rt_strcmp(name, "printf")) return tool_printf(output_fd, argc, argv);
    if (!rt_strcmp(name, "[") || !rt_strcmp(name, "test")) {
        if (*name == '[' && (argc < 2 || rt_strcmp(argv[--argc], "]"))) return -1;
        int status = test_run_expression(argc - 1, argv + 1);
        return status == 2 ? -1 : status;
    }
    if (!rt_strcmp(name, "cd")) {
        const char *dir = argc > 1 ? argv[1] : sh_value("HOME");
        if (dir && !rt_strcmp(dir, "--")) dir = argc > 2 ? argv[2] : sh_value("HOME");
        if (!dir || platform_change_directory(dir)) {
            tool_write_error("sh", "cd failed: ", dir);
            return 1;
        }
        return 0;
    }
    if (!rt_strcmp(name, "exit") || !rt_strcmp(name, "return")) {
        if (argc > 2 || (argc == 2 && rt_parse_uint(argv[1], &value))) return -1;
        int status = argc == 2 ? (int)(value & 255U) : shell_last_status;
        if (*name == 'r') {
            if (!sh_calls) return -1;
            sh_flow = SH_RETURN;
        } else {
            shell_should_exit = 1;
            shell_exit_status = status;
        }
        return status;
    }
    if (!rt_strcmp(name, "break") || !rt_strcmp(name, "continue")) {
        if (!sh_loops || argc != 1) return -1;
        sh_flow = *name == 'b' ? SH_BREAK : SH_CONTINUE;
        return 0;
    }
    if (!rt_strcmp(name, ".")) {
        if (argc < 2) return -1;
        if (argc > 2) return sh_call(0, cmd);
        ++sh_calls;
        int status = sh_source(argv[1]);
        --sh_calls;
        if (sh_flow == SH_RETURN) sh_flow = SH_NORMAL;
        return status;
    }
    if (!rt_strcmp(name, "set")) {
        for (int i = 1; i < argc; ++i) {
            if (!rt_strcmp(argv[i], "--")) return sh_set_shell_positionals_from_argv(argc, argv, i + 1);
            if (*argv[i] != '-' && *argv[i] != '+') return sh_set_shell_positionals_from_argv(argc, argv, i);
            if (sh_options(argv[i], 0)) return 2;
        }
        return 0;
    }
    if (!rt_strcmp(name, "shift")) {
        if (argc > 2 || (argc == 2 && (rt_parse_uint(argv[1], &value) || value > INT_MAX))) return -1;
        return sh_shift_shell_positionals(argc == 2 ? (unsigned int)value : 1U);
    }
    if (!rt_strcmp(name, "export") || !rt_strcmp(name, "unset")) return environment(argc, argv, *name == 'u');
    if (!rt_strcmp(name, "wait")) return wait_jobs(argc, argv);
    if (!rt_strcmp(name, "trap")) return trap(argc, argv);
    if (!rt_strcmp(name, "ulimit")) return stack_limit(argc, argv);
    if (!rt_strcmp(name, "command")) {
        if (argc < 3 || rt_strcmp(argv[1], "-v")) return -1;
        int rc = 0;
        for (int i = 2; i < argc; ++i) if (lookup(argv[i])) rc = 1;
        return rc;
    }
    if (!rt_strcmp(name, "alias")) {
        if (argc == 1) {
            for (size_t i = 0; i < shell_alias_count; ++i) {
                if (rt_write_cstr(1, shell_aliases[i].name) || rt_write_cstr(1, "='") ||
                    rt_write_cstr(1, shell_aliases[i].value) || rt_write_line(1, "'")) return 1;
            }
        }
        for (int i = 1; i < argc; ++i) {
            if (!sh_set_shell_alias(argv[i])) continue;
            const char *v = sh_lookup_shell_alias(argv[i]);
            if (!v || rt_write_line(1, v)) return -1;
        }
        return 0;
    }
    if (!rt_strcmp(name, "history")) {
        for (size_t i = 0; i < shell_history_count; ++i)
            if (rt_write_uint(1, i + 1U) || rt_write_cstr(1, "  ") || rt_write_line(1, shell_history[i])) return 1;
        return 0;
    }
    if (!rt_strcmp(name, "jobs")) {
        for (size_t i = 0; i < shell_jobs_count; ++i) {
            ShJob *job = &shell_jobs[i];
            if (job->active && (rt_write_char(1, '[') || rt_write_uint(1, job->job_id) ||
                rt_write_cstr(1, "] running ") || rt_write_line(1, job->command))) return 1;
        }
        return 0;
    }
    if (!rt_strcmp(name, "fg") || !rt_strcmp(name, "bg")) {
        if (argc > 1 && (rt_parse_uint(argv[1], &value) || value > INT_MAX)) return -1;
        ShJob *job = sh_find_job_by_id((int)value);
        if (!job) { rt_write_line(2, "sh: no such job"); return 1; }
        return *name == 'f' ? sh_wait_job(job) : 0;
    }
    return -1;
}

int sh_builtin(ShCommand *cmd, int output_fd) {
    int status = run(cmd, output_fd);
    if (status >= 0) return status;
    tool_write_error("sh", "invalid arguments or operation failed: ", cmd->argv[0]);
    return 2;
}
