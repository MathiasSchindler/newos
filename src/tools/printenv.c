#define _POSIX_C_SOURCE 200809L

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

int main(int argc, char **argv) {
    int zero_terminated = 0;
    int names_only = 0;
    int quiet = 0;
    int argi = 1;
    int exit_code = 0;

    while (argi < argc) {
        if (rt_strcmp(argv[argi], "--") == 0) {
            argi += 1;
            break;
        }

        if (rt_strcmp(argv[argi], "-0") == 0) {
            zero_terminated = 1;
            argi += 1;
            continue;
        }

        if (rt_strcmp(argv[argi], "-n") == 0) {
            names_only = 1;
            argi += 1;
            continue;
        }

        if (rt_strcmp(argv[argi], "-q") == 0) {
            quiet = 1;
            argi += 1;
            continue;
        }

        if (argv[argi][0] == '-' && argv[argi][1] != '\0') {
            tool_write_usage(argv[0], "[-0] [-n] [-q] [NAME ...]");
            return 1;
        }

        break;
    }

    if (argi >= argc) {
        if (quiet || !tool_print_environment(names_only, zero_terminated)) return 0;
        goto write_error;
    }

    ToolOutputBuffer out;
    tool_output_buffer_init(&out, 1);
    for (; argi < argc; ++argi) {
        const char *value = platform_getenv(argv[argi]);
        if (value != 0) {
            if (!quiet && (tool_output_buffer_write_cstr(&out, names_only ? argv[argi] : value) ||
                           tool_output_buffer_write_char(&out, zero_terminated ? '\0' : '\n'))) goto write_error;
        } else {
            exit_code = 1;
        }
    }

    if (!tool_output_buffer_flush(&out)) return exit_code;
write_error:
    tool_write_error("printenv", "write error", 0);
    return 1;
}
