#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#include <limits.h>

#define CUT_IO_BUFFER_SIZE 8192U

typedef struct {
    unsigned long long start;
    unsigned long long end;
    int open_end;
} CutRange;

typedef enum {
    CUT_MODE_NONE,
    CUT_MODE_CHARS,
    CUT_MODE_BYTES,
    CUT_MODE_FIELDS
} CutMode;

typedef struct {
    CutMode mode;
    const char *selections;
    char delimiter;
    char line_delimiter;
    int complement;
} CutOptions;

static void print_usage(const char *program_name) {
    rt_write_cstr(2, "Usage: ");
    rt_write_cstr(2, program_name);
    rt_write_line(2, " [--complement] [-z] (-b LIST | -c LIST | -f LIST [-d DELIM]) [file ...]");
}

static int parse_uint_span(const char *text, size_t length, unsigned long long *value_out) {
    size_t i = 0;
    unsigned long long value = 0ULL;

    if (length == 0U) {
        return -1;
    }

    while (i < length) {
        unsigned long long digit;

        if (text[i] < '0' || text[i] > '9') {
            return -1;
        }
        digit = (unsigned long long)(text[i] - '0');
        if (value > (ULLONG_MAX - digit) / 10ULL) {
            return -1;
        }
        value = value * 10ULL + digit;
        i += 1U;
    }

    *value_out = value;
    return 0;
}

static int parse_range_token(const char *text, size_t length, CutRange *range) {
    size_t i = 0;
    size_t dash_index = length;

    rt_memset(range, 0, sizeof(*range));

    while (i < length) {
        if (text[i] == '-') {
            dash_index = i;
            break;
        }
        i += 1U;
    }

    if (dash_index == length) {
        if (parse_uint_span(text, length, &range->start) != 0 || range->start == 0ULL) {
            return -1;
        }
        range->end = range->start;
        return 0;
    }

    if (dash_index == 0U) {
        range->start = 1ULL;
    } else if (parse_uint_span(text, dash_index, &range->start) != 0 || range->start == 0ULL) {
        return -1;
    }

    if (dash_index + 1U == length) {
        range->open_end = 1;
        range->end = 0ULL;
    } else if (parse_uint_span(text + dash_index + 1U, length - dash_index - 1U, &range->end) != 0 || range->end < range->start) {
        return -1;
    }

    return 0;
}

static int validate_range_list(const char *text) {
    size_t i = 0;
    size_t token_start = 0;
    size_t count = 0;

    if (text == 0 || text[0] == '\0') {
        return -1;
    }

    while (1) {
        char ch = text[i];

        if (ch == ',' || ch == '\0') {
            CutRange range;
            size_t token_len = i - token_start;

            if (token_len == 0U || parse_range_token(text + token_start, token_len, &range) != 0) {
                return -1;
            }
            count += 1U;

            if (ch == '\0') {
                break;
            }
            token_start = i + 1U;
        }

        i += 1U;
    }

    return count > 0U ? 0 : -1;
}

static int range_list_contains(unsigned long long position, const char *text) {
    size_t i = 0;
    size_t token_start = 0;

    while (1) {
        char ch = text[i];

        if (ch == ',' || ch == '\0') {
            CutRange range;

            if (parse_range_token(text + token_start, i - token_start, &range) == 0 &&
                position >= range.start && (range.open_end || position <= range.end)) {
                return 1;
            }
            if (ch == '\0') {
                break;
            }
            token_start = i + 1U;
        }

        i += 1U;
    }

    return 0;
}

static int cut_position_matches(unsigned long long position,
                                const char *list,
                                int complement) {
    int included = range_list_contains(position, list);
    return complement ? !included : included;
}

static int cut_byte_stream(int fd, const CutOptions *options, ToolOutputBuffer *out) {
    char buffer[CUT_IO_BUFFER_SIZE];
    long bytes_read;
    unsigned long long position = 1;

    while ((bytes_read = platform_read(fd, buffer, sizeof(buffer))) > 0) {
        long i;
        size_t used = 0;

        for (i = 0; i < bytes_read; ++i) {
            char ch = buffer[i];

            if (ch == options->line_delimiter) {
                buffer[used++] = ch;
                position = 1;
                continue;
            }

            if (cut_position_matches(position, options->selections, options->complement)) buffer[used++] = ch;

            position += 1;
        }
        if (tool_output_buffer_write(out, buffer, used)) return -1;
    }

    return bytes_read < 0 ? -1 : 0;
}

static void remove_pending_prefix(char *pending, size_t *pending_len, size_t count) {
    size_t i;

    for (i = count; i < *pending_len; ++i) {
        pending[i - count] = pending[i];
    }
    *pending_len -= count;
}

static int consume_pending_graphemes(char *pending,
                                     size_t *pending_len,
                                     unsigned long long *position,
                                     const CutOptions *options,
                                     ToolOutputBuffer *out,
                                     int force) {
    if (!force && rt_text_has_incomplete_tail(pending, *pending_len)) {
        return 0;
    }

    while (*pending_len > 0U) {
        RtGraphemeCluster cluster;
        size_t emit_len;

        if (rt_grapheme_next(pending, *pending_len, 0U, &cluster) != 0) {
            return -1;
        }
        if (cluster.end == *pending_len && !force) {
            return 0;
        }
        emit_len = cluster.end;

        if (cut_position_matches(*position, options->selections, options->complement) && tool_output_buffer_write(out, pending, emit_len)) {
            return -1;
        }
        remove_pending_prefix(pending, pending_len, emit_len);
        *position += 1ULL;
    }

    return 0;
}

static int cut_codepoint_stream(int fd, const CutOptions *options, ToolOutputBuffer *out) {
    char chunk[CUT_IO_BUFFER_SIZE];
    char *pending = 0;
    size_t pending_len = 0U;
    size_t pending_capacity = 0U;
    unsigned long long position = 1ULL;
    long bytes_read;

    while ((bytes_read = platform_read(fd, chunk, sizeof(chunk))) > 0) {
        long i;

        for (i = 0; i < bytes_read; ++i) {
            char ch = chunk[i];

            if (ch == options->line_delimiter) {
                if (consume_pending_graphemes(pending, &pending_len, &position, options, out, 1) != 0 ||
                    tool_output_buffer_write_char(out, ch)) {
                    rt_free(pending);
                    return -1;
                }
                pending_len = 0U;
                position = 1ULL;
            } else {
                if (pending_len == pending_capacity) {
                    size_t new_capacity = pending_capacity == 0U ? 16U : pending_capacity * 2U;
                    char *new_pending = (char *)rt_realloc(pending, new_capacity);

                    if (new_pending == 0) {
                        rt_free(pending);
                        return -1;
                    }
                    pending = new_pending;
                    pending_capacity = new_capacity;
                }
                pending[pending_len++] = ch;
                if (consume_pending_graphemes(pending, &pending_len, &position, options, out, 0) != 0) {
                    rt_free(pending);
                    return -1;
                }
            }
        }
    }

    if (bytes_read < 0) {
        rt_free(pending);
        return -1;
    }

    if (consume_pending_graphemes(pending, &pending_len, &position, options, out, 1) != 0) {
        rt_free(pending);
        return -1;
    }
    rt_free(pending);
    return 0;
}

static int cut_field_stream(int fd, const CutOptions *options, ToolOutputBuffer *out) {
    char chunk[CUT_IO_BUFFER_SIZE];
    long bytes_read;
    unsigned long long field_no = 1;
    int first = cut_position_matches(1, options->selections, options->complement);
    int selected = first, wrote_field = first;

    while ((bytes_read = platform_read(fd, chunk, sizeof(chunk))) > 0) {
        size_t i = 0, length = (size_t)bytes_read;
        while (i < length) {
            size_t start = i;
            while (i < length && chunk[i] != options->delimiter && chunk[i] != options->line_delimiter) ++i;
            if (selected && tool_output_buffer_write(out, chunk + start, i - start)) return -1;
            if (i == length) break;
            if (chunk[i++] == options->line_delimiter) {
                if (tool_output_buffer_write_char(out, options->line_delimiter)) return -1;
                field_no = 1;
                selected = wrote_field = first;
            } else {
                /* Emit separators on field entry, even if the selected field is empty. */
                selected = cut_position_matches(++field_no, options->selections, options->complement);
                if (selected && wrote_field && tool_output_buffer_write_char(out, options->delimiter)) return -1;
                if (selected) wrote_field = 1;
            }
        }
    }
    return bytes_read < 0 ? -1 : 0;
}

static int cut_stream(int fd, const CutOptions *options) {
    static ToolOutputBuffer out;
    int result;
    tool_output_buffer_init(&out, 1);
    if (options->mode == CUT_MODE_FIELDS) {
        result = cut_field_stream(fd, options, &out);
    } else if (options->mode == CUT_MODE_BYTES) {
        result = cut_byte_stream(fd, options, &out);
    } else {
        result = cut_codepoint_stream(fd, options, &out);
    }
    return result ? result : tool_output_buffer_flush(&out);
}

static int parse_options(int argc, char **argv, CutOptions *options, int *arg_index_out) {
    int arg_index = 1;

    rt_memset(options, 0, sizeof(*options));
    options->delimiter = '\t';
    options->line_delimiter = '\n';

    while (arg_index < argc && argv[arg_index][0] == '-' && argv[arg_index][1] != '\0') {
        if (rt_strcmp(argv[arg_index], "--") == 0) {
            arg_index += 1;
            break;
        }

        if (rt_strcmp(argv[arg_index], "--complement") == 0) {
            options->complement = 1;
            arg_index += 1;
            continue;
        }

        if (rt_strcmp(argv[arg_index], "-z") == 0 || rt_strcmp(argv[arg_index], "--zero-terminated") == 0) {
            options->line_delimiter = '\0';
            arg_index += 1;
            continue;
        }

        if ((rt_strcmp(argv[arg_index], "-b") == 0 ||
             rt_strcmp(argv[arg_index], "-c") == 0 ||
             rt_strcmp(argv[arg_index], "-f") == 0) &&
            arg_index + 1 < argc) {
            if (validate_range_list(argv[arg_index + 1]) != 0) {
                return -1;
            }
            options->selections = argv[arg_index + 1];
            if (argv[arg_index][1] == 'f') {
                options->mode = CUT_MODE_FIELDS;
            } else if (argv[arg_index][1] == 'b') {
                options->mode = CUT_MODE_BYTES;
            } else {
                options->mode = CUT_MODE_CHARS;
            }
            arg_index += 2;
            continue;
        }

        if (rt_strcmp(argv[arg_index], "-d") == 0 && arg_index + 1 < argc) {
            if (argv[arg_index + 1][0] == '\0') {
                return -1;
            }
            options->delimiter = argv[arg_index + 1][0];
            arg_index += 2;
            continue;
        }

        return -1;
    }

    if (options->mode == CUT_MODE_NONE) {
        return -1;
    }

    *arg_index_out = arg_index;
    return 0;
}

int main(int argc, char **argv) {
    CutOptions options;
    int arg_index = 1;
    int i;
    int exit_code = 0;

    if (parse_options(argc, argv, &options, &arg_index) != 0) {
        print_usage(argv[0]);
        return 1;
    }

    if (arg_index >= argc) {
        if (!cut_stream(0, &options)) return 0;
        rt_write_line(2, "cut: I/O error on stdin");
        return 1;
    }

    for (i = arg_index; i < argc; ++i) {
        int fd;
        int should_close;

        if (tool_open_input(argv[i], &fd, &should_close) != 0) {
            rt_write_cstr(2, "cut: cannot open ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
            continue;
        }

        if (cut_stream(fd, &options) != 0) {
            rt_write_cstr(2, "cut: I/O error on ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
        }

        tool_close_input(fd, should_close);
    }

    return exit_code;
}
