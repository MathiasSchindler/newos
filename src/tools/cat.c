#include "tool_cat.h"

#define CAT_BUFFER_SIZE 16384U

typedef struct {
    int number_all;
    int number_nonblank;
    int squeeze_blank;
    int show_nonprinting;
    int show_tabs;
    int show_ends;
    int unbuffered;
} CatOptions;

typedef struct {
    unsigned long long next_line_number;
    int at_line_start;
    unsigned int blank_run;
} CatState;

static void print_usage(const char *program_name) {
    rt_write_cstr(2, "Usage: ");
    rt_write_cstr(2, program_name);
    rt_write_line(2, " [-n] [-b] [-s] [-u] [-v] [-E] [-T] [-A] [file ...]");
}

static int write_line_number(ToolOutputBuffer *out, unsigned long long value) {
    char digits[32] = "      ";
    size_t n = rt_unsigned_to_string(value, digits + 6, sizeof(digits) - 6);
    digits[6 + n] = '\t';
    size_t start = n < 6 ? n : 6;
    return tool_output_buffer_write(out, digits + start, 7 + n - start);
}

static int write_visible_char(ToolOutputBuffer *out, unsigned char ch, const CatOptions *options) {
    if (ch == '\n') {
        return options->show_ends ? tool_output_buffer_write(out, "$\n", 2) :
                                    tool_output_buffer_write_char(out, '\n');
    }

    if (ch == '\t') {
        if (options->show_tabs) {
            return tool_output_buffer_write(out, "^I", 2);
        }
        return tool_output_buffer_write_char(out, '\t');
    }

    if (!options->show_nonprinting) {
        return tool_output_buffer_write_char(out, (char)ch);
    }

    if (ch >= 128U) {
        if (tool_output_buffer_write(out, "M-", 2) != 0) {
            return -1;
        }
        ch = (unsigned char)(ch - 128U);
    }

    if (ch == 127U) {
        return tool_output_buffer_write(out, "^?", 2);
    }

    if (ch < 32U) {
        if (tool_output_buffer_write_char(out, '^') != 0) {
            return -1;
        }
        return tool_output_buffer_write_char(out, (char)(ch + 64U));
    }

    return tool_output_buffer_write_char(out, (char)ch);
}

static int cat_transform_fd(int fd, const CatOptions *options, CatState *state) {
    char buffer[CAT_BUFFER_SIZE];
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, 1);

    for (;;) {
        long bytes_read = platform_read(fd, buffer, sizeof(buffer));
        long i;

        if (bytes_read < 0) {
            return -1;
        }
        if (bytes_read == 0) {
            return 0;
        }

        for (i = 0; i < bytes_read; ++i) {
            char ch = buffer[i];
            int blank_line = state->at_line_start && ch == '\n';

            if (options->squeeze_blank && blank_line && state->blank_run > 0U) {
                continue;
            }

            if (state->at_line_start && (options->number_nonblank ? ch != '\n' : options->number_all)) {
                if (write_line_number(&out, state->next_line_number++)) return -1;
            }

            if (!options->unbuffered && ch != '\n') {
                long start = i;
                if (!options->show_nonprinting && !options->show_tabs)
                    i += (long)rt_find_byte(buffer + i, (size_t)(bytes_read - i), '\n');
                else while (i < bytes_read) {
                    unsigned char c = (unsigned char)buffer[i];
                    if (c == '\n' || (options->show_tabs && c == '\t') ||
                        (options->show_nonprinting && (c < 32 || c >= 127))) break;
                    ++i;
                }
                if (i > start) {
                    if (tool_output_buffer_write(&out, buffer + start, (size_t)(i - start))) return -1;
                    state->blank_run = 0;
                    state->at_line_start = 0;
                    --i;
                    continue;
                }
            }
            if (write_visible_char(&out, (unsigned char)ch, options) ||
                (options->unbuffered && tool_output_buffer_flush(&out))) return -1;

            if (ch == '\n') {
                state->blank_run = (unsigned int)blank_line;
                state->at_line_start = 1;
            } else {
                state->blank_run = 0U;
                state->at_line_start = 0;
            }
        }
        if (tool_output_buffer_flush(&out)) return -1;
    }
}

static int cat_path(const char *path, const CatOptions *options, CatState *state) {
    int fd;
    int should_close;
    int result;

    if (tool_open_input(path, &fd, &should_close) != 0) {
        return -1;
    }

    result = cat_transform_fd(fd, options, state);
    tool_close_input(fd, should_close);
    return result;
}

int main(int argc, char **argv) {
    CatOptions options;
    CatState state;
    int argi = 1;
    int exit_code = 0;
    int i;

    rt_memset(&options, 0, sizeof(options));
    rt_memset(&state, 0, sizeof(state));
    state.next_line_number = 1ULL;
    state.at_line_start = 1;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *flag = argv[argi] + 1;

        if (rt_strcmp(argv[argi], "--") == 0) {
            argi += 1;
            break;
        }

        while (*flag != '\0') {
            if (*flag == 'n') {
                options.number_all = 1;
            } else if (*flag == 'b') {
                options.number_all = 0;
                options.number_nonblank = 1;
            } else if (*flag == 's') {
                options.squeeze_blank = 1;
            } else if (*flag == 'u') {
                options.unbuffered = 1;
            } else if (*flag == 'v') {
                options.show_nonprinting = 1;
            } else if (*flag == 'E') {
                options.show_ends = 1;
            } else if (*flag == 'T') {
                options.show_tabs = 1;
            } else if (*flag == 'e') {
                options.show_nonprinting = 1;
                options.show_ends = 1;
            } else if (*flag == 't') {
                options.show_nonprinting = 1;
                options.show_tabs = 1;
            } else if (*flag == 'A') {
                options.show_nonprinting = 1;
                options.show_ends = 1;
                options.show_tabs = 1;
            } else {
                print_usage(argv[0]);
                return 1;
            }
            flag += 1;
        }

        argi += 1;
    }

    if (!options.number_all && !options.number_nonblank && !options.squeeze_blank &&
        !options.show_nonprinting && !options.show_tabs && !options.show_ends) {
        static char buffer[TOOL_CAT_BLOCK_SIZE];
        return tool_cat_raw(1, argc - argi, argv + argi, buffer);
    }
    if (argi >= argc) {
        if (cat_path(NULL, &options, &state) != 0) {
            rt_write_line(2, "cat: stdin: I/O error");
            return 1;
        }
        return 0;
    }

    for (i = argi; i < argc; ++i) {
        if (cat_path(argv[i], &options, &state) != 0) {
            rt_write_cstr(2, "cat: ");
            rt_write_cstr(2, argv[i]);
            rt_write_line(2, ": I/O error");
            exit_code = 1;
        }
    }

    return exit_code;
}
