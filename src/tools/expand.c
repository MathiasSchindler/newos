#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define EXPAND_MAX_TABSTOPS 32

typedef struct {
    unsigned long long stops[EXPAND_MAX_TABSTOPS];
    size_t stop_count;
    int initial_only;
    int zero_terminated;
} ExpandOptions;

static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-iz] [-t TABSTOP[,TABSTOP...]] [file ...]");
}

#define parse_tabstop_list(text, options) tool_parse_tabstop_list((text), (options)->stops, EXPAND_MAX_TABSTOPS, &(options)->stop_count)

static int expand_stream(int fd, const ExpandOptions *options) {
    static ToolOutputBuffer out;
    char buffer[4096 + 8];
    size_t carry = 0U;
    unsigned long long column = 0ULL;
    int leading = 1;
    long bytes_read;

    tool_output_buffer_init(&out, 1);
    do {
        bytes_read = platform_read(fd, buffer + carry, sizeof(buffer) - carry);
        if (bytes_read < 0) return -1;
        size_t total = carry + (size_t)bytes_read;
        size_t index = 0U;

        carry = 0U;
        while (index < total) {
            RtTextSegment segment;
            size_t start = index;
            unsigned char first = options->initial_only && leading ? '!' : ' ';
            while (index < total && (unsigned char)buffer[index] >= first &&
                   (unsigned char)buffer[index] <= '~') ++index;
            if (index != start) {
                if (tool_output_buffer_write(&out, buffer + start, index - start)) return -1;
                column += index - start;
                leading = 0;
                continue;
            }

            if (rt_text_next_segment(buffer, total, index, &segment) != 0) {
                return -1;
            }
            if (bytes_read && (segment.flags & RT_TEXT_SEGMENT_INCOMPLETE) != 0U) {
                carry = total - index;
                memmove(buffer, buffer + index, carry);
                break;
            }

            if (segment.codepoint == '\t' && (!options->initial_only || leading)) {
                unsigned long long stop = tool_next_tabstop(options->stops, options->stop_count, column);
                unsigned long long spaces = stop > column ? stop - column : 1ULL;
                if (tool_format_pad(&out, ' ', (size_t)spaces) != 0) {
                    return -1;
                }
                column += spaces;
            } else {
                if (tool_output_buffer_write(&out, buffer + segment.start, segment.end - segment.start) != 0) {
                    return -1;
                }

                if (segment.codepoint == '\n' || segment.codepoint == '\r' || (options->zero_terminated && segment.codepoint == 0U)) {
                    column = 0ULL;
                    leading = 1;
                } else if (segment.codepoint == '\t') {
                    unsigned long long stop = tool_next_tabstop(options->stops, options->stop_count, column);
                    column = stop > column ? stop : column + 1ULL;
                } else {
                    column = rt_text_apply_segment_width_tabstop(column, &segment, 8U);
                    if (leading && !(segment.flags & RT_TEXT_SEGMENT_ANSI) &&
                        !rt_text_segment_is_space(buffer, total, &segment)) {
                        leading = 0;
                    }
                }
            }
            index = segment.end;
        }
    } while (bytes_read);

    return tool_output_buffer_flush(&out);
}

int main(int argc, char **argv) {
    ExpandOptions options;
    int argi = 1;
    int exit_code = 0;

    options.stops[0] = 8ULL;
    options.stop_count = 1U;
    options.initial_only = 0;
    options.zero_terminated = 0;

    while (argi < argc && argv[argi][0] == '-') {
        if (rt_strcmp(argv[argi], "-i") == 0) {
            options.initial_only = 1;
            argi += 1;
        } else if (rt_strcmp(argv[argi], "-z") == 0 || rt_strcmp(argv[argi], "--zero-terminated") == 0) {
            options.zero_terminated = 1;
            argi += 1;
        } else if (rt_strcmp(argv[argi], "-t") == 0) {
            if (argi + 1 >= argc || parse_tabstop_list(argv[argi + 1], &options) != 0) {
                print_usage(argv[0]);
                return 1;
            }
            argi += 2;
        } else if (rt_strcmp(argv[argi], "--") == 0) {
            argi += 1;
            break;
        } else if (rt_strcmp(argv[argi], "-") == 0) {
            break;
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (argi == argc) {
        if (!expand_stream(0, &options)) return 0;
        rt_write_line(2, "expand: I/O error on stdin");
        return 1;
    }

    for (; argi < argc; ++argi) {
        int fd;
        int should_close;

        if (tool_open_input(argv[argi], &fd, &should_close) != 0) {
            tool_write_error("expand", "cannot open ", argv[argi]);
            exit_code = 1;
            continue;
        }

        if (expand_stream(fd, &options) != 0) {
            tool_write_error("expand", "I/O error on ", argv[argi]);
            exit_code = 1;
        }

        tool_close_input(fd, should_close);
    }

    return exit_code;
}
