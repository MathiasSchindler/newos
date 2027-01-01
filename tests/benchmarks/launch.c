#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#ifdef NEWOS_MACOS_NEWLINKER
#include "../../src/arch/aarch64/macos/syscall.h"
extern char **environ;
#endif

typedef unsigned long long Time;

static int launch(char **args, int spawn) {
#ifdef NEWOS_MACOS_NEWLINKER
    if (spawn) {
        /* Benchmark only: absolute path, inherited environment and descriptors,
           no spawn attributes or file actions. */
        int pid = -1;
        long rc = darwin_raw_syscall5(DARWIN_SYS_POSIX_SPAWN, (long)&pid, (long)args[0],
                                      0, (long)args, (long)environ);
        return rc == 0 && pid > 0 ? pid : -1;
    }
#else
    (void)spawn;
#endif
    int pid = platform_fork_process();
    if (pid == 0) {
        if (!args) platform_exit_child(0);
        platform_exec_process(args);
        platform_exit_child(126);
    }
    return pid;
}

static int measure(ToolOutputBuffer *out, unsigned int round, const char *label,
                   char **args, int expected, unsigned int operations, int spawn) {
    int status;
    Time start = platform_get_monotonic_time_ns();
    int pid = launch(args, spawn);
    Time parent = platform_get_monotonic_time_ns();
    if (pid < 0 || platform_wait_process(pid, &status)) {
        tool_write_error("launchbench", "launch or wait failed: ", label);
        return -1;
    }
    Time end = platform_get_monotonic_time_ns();
    if (status != expected) {
        tool_write_error("launchbench", "unexpected exit status: ", label);
        return -1;
    }
    if (!start || parent < start || end <= parent) {
        tool_write_error("launchbench", "invalid clock interval: ", label);
        return -1;
    }
    int error = tool_output_buffer_write_uint(out, round) ||
           tool_output_buffer_write_cstr(out, spawn ? ",spawn," : ",fork,") ||
           tool_output_buffer_write_cstr(out, label) ||
           tool_output_buffer_write_char(out, ',') || tool_output_buffer_write_uint(out, operations) ||
           tool_output_buffer_write_char(out, ',') || tool_output_buffer_write_uint(out, parent - start) ||
           tool_output_buffer_write_char(out, ',') || tool_output_buffer_write_uint(out, end - parent) ||
           tool_output_buffer_write_char(out, ',') || tool_output_buffer_write_uint(out, end - start) ||
           tool_output_buffer_write_char(out, '\n');
    if (error) rt_write_line(2, "launchbench: cannot write report");
    return error;
}

int main(int argc, char **argv) {
    unsigned long long rounds;
    if (argc != 3 || argv[1][0] != '/' || rt_parse_uint(argv[2], &rounds) || !rounds || rounds > 1000) {
        rt_write_line(2, "Usage: launchbench ABSOLUTE_BIN_DIR ROUNDS (1-1000)");
        return 2;
    }
    int report = platform_save_fd(1);
    int input = platform_open_read("/dev/null");
    int output = platform_open_write_mode("/dev/null", 0600, 0);
    if (report < 0 || input < 0 || output < 0 || platform_replace_fd(input, 0) < 0 ||
        platform_replace_fd(output, 1) < 0 || platform_close(input) || platform_close(output)) {
        rt_write_line(2, "launchbench: cannot redirect standard streams");
        return 1;
    }
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, report);
    if (tool_output_buffer_write_cstr(&out, "round,method,case,operations,parent_ns,wait_ns,total_ns\n"))
        goto write_error;
    char path[4096], shell[4096];
    if (rt_join_path(argv[1], "sh", shell, sizeof(shell))) goto path_error;
    char *loop = "i=0; while [ \"$i\" -lt 16 ]; do \"$@\" || exit 1; i=$((i+1)); done";
    for (unsigned int round = 0; round <= rounds; ++round) {
        if (measure(&out, round, "fork-exit", 0, 0, 1, 0)) return 1;
        static const char tools[][10] = {"true", "false", "echo", "printf", "basename", "cat", "head", "wc", "mkdir", "sh"};
        size_t count = sizeof(tools) / sizeof(tools[0]);
        for (size_t j = 0; j < count; ++j) {
            const char *tool = tools[(j + round) % count];
            if (rt_join_path(argv[1], tool, path, sizeof(path))) goto path_error;
            char *cmd[] = {path, 0, 0, 0};
            if (!rt_strcmp(tool, "echo") || !rt_strcmp(tool, "printf")) cmd[1] = "hello";
            if (!rt_strcmp(tool, "basename")) cmd[1] = "/tmp/hello";
            if (!rt_strcmp(tool, "wc")) cmd[1] = "-c";
            if (!rt_strcmp(tool, "mkdir")) { cmd[1] = "-p"; cmd[2] = "."; }
            if (!rt_strcmp(tool, "sh")) { cmd[1] = "-c"; cmd[2] = "true"; }
            int expected = !rt_strcmp(tool, "false");
#ifdef NEWOS_MACOS_NEWLINKER
            for (int k = 0; k < 2; ++k) {
                if (measure(&out, round, tool, cmd, expected, 1, (round + k) % 2)) return 1;
            }
#else
            if (measure(&out, round, tool, cmd, expected, 1, 0)) return 1;
#endif
        }
        static char batches[][5][16] = {
            {"wc", "-l", "", "resident-wc", "external-wc"},
            {"mkdir", "-p", ".", "resident-mkdir", "external-mkdir"},
            {"echo", "hello", "", "resident-echo", "external-echo"},
            {"true", "", "", "resident-true", "external-true"}
        };
        for (size_t i = 0; i < sizeof(batches) / sizeof(batches[0]); ++i) {
            char (*batch)[16] = batches[i];
            if (rt_join_path(argv[1], batch[0], path, sizeof(path))) goto path_error;
            for (int j = 0; j < 2; ++j) {
                int external = (round + j) % 2;
                char *cmd[] = {shell, "-c", loop, "batch", external ? path : batch[0],
                               batch[1][0] ? batch[1] : 0, batch[2][0] ? batch[2] : 0, 0};
                if (measure(&out, round, batch[3 + external], cmd, 0, 16, 0)) return 1;
            }
        }
    }
    if (tool_output_buffer_flush(&out) || platform_close(report)) goto write_error;
    return 0;
path_error:
    rt_write_line(2, "launchbench: binary path too long");
    return 1;
write_error:
    rt_write_line(2, "launchbench: cannot write report");
    return 1;
}
