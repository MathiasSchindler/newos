#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

static void print_usage(const char *program_name) {
    rt_write_cstr(2, "Usage: ");
    rt_write_cstr(2, program_name);
    rt_write_line(2, " [-p] [-v] [-m mode] directory ...");
}

static int parse_octal_mode(const char *text, unsigned int *mode_out) {
    unsigned long long value = 0;
    size_t i = 0;

    if (text == 0 || text[0] == '\0') {
        return -1;
    }

    while (text[i] != '\0') {
        if (text[i] < '0' || text[i] > '7') {
            return -1;
        }
        value = (value * 8ULL) + (unsigned long long)(text[i] - '0');
        if (value > 07777U) {
            return -1;
        }
        i += 1U;
    }

    *mode_out = (unsigned int)value;
    return 0;
}

static int parse_mode_arg(const char *text, unsigned int *mode_out) {
    if (parse_octal_mode(text, mode_out) == 0) {
        return 0;
    }
    return tool_apply_symbolic_mode(text, 0777U, TOOL_SYMBOLIC_MODE_X_ALWAYS, mode_out);
}

int main(int argc, char **argv) {
    int create_parents = 0;
    int verbose = 0;
    unsigned int mode = TOOL_MKDIR_DEFAULT_MODE;
    int first_path_index = 1;
    int i;

    for (i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        size_t j;

        if (rt_strcmp(arg, "--") == 0) {
            first_path_index = i + 1;
            break;
        }

        if (arg[0] != '-' || arg[1] == '\0') {
            first_path_index = i;
            break;
        }

        for (j = 1; arg[j] != '\0'; ++j) {
            if (arg[j] == 'p') {
                create_parents = 1;
            } else if (arg[j] == 'v') {
                verbose = 1;
            } else if (arg[j] == 'm') {
                const char *mode_text = (arg[j + 1] != '\0') ? (arg + j + 1) : ((i + 1 < argc) ? argv[++i] : 0);
                if (parse_mode_arg(mode_text, &mode) != 0) {
                    print_usage(argv[0]);
                    return 1;
                }
                break;
            } else {
                print_usage(argv[0]);
                return 1;
            }
        }
        first_path_index = i + 1;
    }

    if (first_path_index >= argc) {
        print_usage(argv[0]);
        return 1;
    }

    return tool_mkdir_paths(argc - first_path_index, argv + first_path_index, create_parents, mode, verbose);
}
