#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#include <limits.h>

#define CUT_IO_BUFFER_SIZE 8192U

typedef struct {
    unsigned long long start;
    unsigned long long end;
} CutRange;

typedef enum {
    CUT_MODE_NONE,
    CUT_MODE_CHARS,
    CUT_MODE_BYTES,
    CUT_MODE_FIELDS
} CutMode;

typedef struct {
    CutMode mode;
    CutRange local[8];
    CutRange *ranges;
    size_t range_count;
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
        range->end = ULLONG_MAX;
    } else if (parse_uint_span(text + dash_index + 1U, length - dash_index - 1U, &range->end) != 0 || range->end < range->start) {
        return -1;
    }

    return 0;
}

static int compare_ranges(const void *a, const void *b) {
    const CutRange *left = a, *right = b;
    return (left->start > right->start) - (left->start < right->start);
}

static int parse_ranges(const char *text, CutOptions *options) {
    size_t count = 1, start = 0;
    for (size_t i = 0; text[i]; ++i) count += text[i] == ',';
    if (options->ranges != options->local) rt_free(options->ranges);
    options->ranges = options->local;
    if (count > sizeof(options->local) / sizeof(options->local[0])) {
        options->ranges = rt_malloc_array(count, sizeof(CutRange));
        if (!options->ranges) return -1;
    }
    CutRange *ranges = options->ranges;
    for (size_t i = 0; i < count; ++i) {
        size_t end = start;
        while (text[end] && text[end] != ',') ++end;
        if (parse_range_token(text + start, end - start, &ranges[i])) return -1;
        start = end + 1;
    }
    if (count > 1) rt_sort(ranges, count, sizeof(CutRange), compare_ranges);
    options->range_count = 1;
    for (size_t i = 1; i < count; ++i) {
        CutRange *last = &ranges[options->range_count - 1];
        if (ranges[i].start - 1 > last->end) ranges[options->range_count++] = ranges[i];
        else if (ranges[i].end > last->end) last->end = ranges[i].end;
    }
    return 0;
}

static int cut_position_matches(unsigned long long position, const CutOptions *options) {
    for (size_t i = 0; i < options->range_count; ++i) {
        if (position < options->ranges[i].start) break;
        if (position <= options->ranges[i].end) return !options->complement;
    }
    return options->complement;
}

/* Each byte in this span starts a position. Clip the sorted ranges to it. */
static int cut_span(ToolOutputBuffer *out, const CutOptions *options, const char *data,
                    size_t length, unsigned long long offset) {
    size_t previous = 0;
    for (size_t i = 0; i < options->range_count; ++i) {
        const CutRange *r = &options->ranges[i];
        if (r->end <= offset) continue;
        if (r->start - 1 >= offset + length) break;
        size_t start = r->start > offset ? (size_t)(r->start - 1 - offset) : 0;
        size_t end = r->end - offset < length ? (size_t)(r->end - offset) : length;
        if (options->complement) {
            if (tool_output_buffer_write(out, data + previous, start - previous)) return -1;
        } else if (tool_output_buffer_write(out, data + start, end - start)) return -1;
        previous = end;
    }
    return options->complement ? tool_output_buffer_write(out, data + previous, length - previous) : 0;
}

static int cut_position_stream(int fd, const CutOptions *options, ToolOutputBuffer *out) {
    char chunk[CUT_IO_BUFFER_SIZE + 4];
    RtGraphemeState cluster = {0};
    unsigned long long position = 0;
    size_t carry = 0;
    int chars = options->mode == CUT_MODE_CHARS;
    long bytes_read;

    do {
        bytes_read = platform_read(fd, chunk + carry, CUT_IO_BUFFER_SIZE);
        if (bytes_read < 0) return -1;
        size_t total = carry + (size_t)bytes_read, i = 0;
        carry = 0;
        while (i < total) {
            size_t start = i;
            if (!chars) {
                i += rt_find_byte(chunk + i, total - i, (unsigned char)options->line_delimiter);
            } else if (!cluster.after_joiner && cluster.previous_codepoint != '\r') {
                while (i < total && chunk[i] != options->line_delimiter &&
                       (unsigned char)chunk[i] < 128U && chunk[i] != '\r') ++i;
            }
            if (i > start) {
                if (cut_span(out, options, chunk + start, i - start, position)) return -1;
                position += i - start;
                /* A following combining mark still belongs to the last ASCII byte. */
                if (chars && (i == total || chunk[i] != options->line_delimiter)) {
                    unsigned int width;
                    rt_grapheme_state_push(&cluster, (unsigned char)chunk[i - 1], 1, &width);
                }
                if (i == total) break;
            }
            if (chunk[i] == options->line_delimiter) {
                if (tool_output_buffer_write_char(out, chunk[i++])) return -1;
                position = 0;
                if (cluster.active) rt_grapheme_state_reset(&cluster);
                continue;
            }
            start = i;
            unsigned int cp, width;
            if (rt_utf8_decode(chunk, total, &i, &cp)) {
                if (bytes_read && rt_utf8_sequence_length((unsigned char)chunk[start]) > total - start) {
                    carry = total - start;
                    memmove(chunk, chunk + start, carry);
                    break;
                }
                cp = (unsigned char)chunk[start];
                i = start + 1;
            }
            int boundary = rt_grapheme_state_push(&cluster, cp, 1, &width);
            if (!position || boundary) {
                ++position;
                /* Only a joiner extending a cluster binds the following character. */
                cluster.after_joiner = 0;
            }
            if (cut_position_matches(position, options) &&
                tool_output_buffer_write(out, chunk + start, i - start)) return -1;
        }
    } while (bytes_read);
    return 0;
}

static int cut_field_stream(int fd, const CutOptions *options, ToolOutputBuffer *out) {
    char chunk[CUT_IO_BUFFER_SIZE];
    long bytes_read;
    unsigned long long field_no = 1;
    int first = cut_position_matches(1, options);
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
                selected = cut_position_matches(++field_no, options);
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
    } else {
        result = cut_position_stream(fd, options, &out);
    }
    return result ? result : tool_output_buffer_flush(&out);
}

static int parse_options(int argc, char **argv, CutOptions *options, int *arg_index_out) {
    int arg_index = 1;

    rt_memset(options, 0, sizeof(*options));
    options->ranges = options->local;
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
            if (parse_ranges(argv[arg_index + 1], options) != 0) {
                return -1;
            }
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
        exit_code = 1;
        goto done;
    }

    if (arg_index >= argc) {
        if (cut_stream(0, &options)) {
            rt_write_line(2, "cut: I/O error on stdin");
            exit_code = 1;
        }
        goto done;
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

done:
    if (options.ranges != options.local) rt_free(options.ranges);
    return exit_code;
}
