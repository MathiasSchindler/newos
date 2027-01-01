#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef struct {
    char separator[32];
    size_t separator_len;
} TacOptions;

static int print_usage_and_fail(const char *program_name) {
    tool_write_usage(program_name, "[-s SEP|-0] [file ...]");
    return 1;
}

static int tac_file(const char *path, const TacOptions *options) {
    static ToolOutputBuffer out;
    unsigned char *buffer;
    size_t end, n = options->separator_len;
    if (tool_read_all_input_report(path, &buffer, &end, "tac")) return 1;
    tool_output_buffer_init(&out, 1);
    int terminated = end >= n && !memcmp(buffer + end - n, options->separator, n);
    size_t pos = terminated ? end - n : end;
    while (pos >= n) {
        if (buffer[pos - 1] != (unsigned char)options->separator[n - 1] ||
            (n > 1 && memcmp(buffer + pos - n, options->separator, n))) {
            --pos;
            continue;
        }
        if (tool_output_buffer_write(&out, (const char *)buffer + pos, end - pos)) goto failed;
        end = pos;
        pos -= n;
        if (!terminated && !(n == 1 && options->separator[0] == '\n')) {
            if (tool_output_buffer_write(&out, options->separator, n)) goto failed;
            end -= n;
        }
    }
    if (tool_output_buffer_write(&out, (const char *)buffer, end) || tool_output_buffer_flush(&out)) goto failed;
    rt_free(buffer);
    return 0;
failed:
    rt_free(buffer);
    tool_write_error("tac", "write error", 0);
    return 1;
}

int main(int argc, char **argv) {
    TacOptions options;
    int i = 1;
    int exit_code = 0;

    options.separator[0] = '\n';
    options.separator[1] = '\0';
    options.separator_len = 1U;

    while (i < argc && argv[i][0] == '-') {
        if (rt_strcmp(argv[i], "-s") == 0) {
            if (i + 1 >= argc ||
                tool_parse_escaped_string(argv[i + 1], options.separator, sizeof(options.separator), &options.separator_len) != 0 ||
                options.separator_len == 0U) {
                return print_usage_and_fail(argv[0]);
            }
            i += 2;
        } else if (rt_strcmp(argv[i], "-0") == 0) {
            options.separator[0] = '\0';
            options.separator[1] = '\0';
            options.separator_len = 1U;
            i += 1;
        } else if (rt_strcmp(argv[i], "--") == 0) {
            i += 1;
            break;
        } else if (rt_strcmp(argv[i], "-") == 0) {
            break;
        } else {
            return print_usage_and_fail(argv[0]);
        }
    }

    if (i == argc) {
        return tac_file(0, &options);
    }

    for (; i < argc; ++i) {
        if (tac_file(argv[i], &options)) exit_code = 1;
    }

    return exit_code;
}
