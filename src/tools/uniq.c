#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define UNIQ_READ_SIZE 65536U

typedef struct {
    int count_only;
    int duplicates_only;
    int unique_only;
    int ignore_case;
    int zero_terminated;
    unsigned long long skip_fields;
    unsigned long long skip_chars;
    unsigned long long max_chars;
} UniqOptions;

static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-cduiz] [-f FIELDS] [-s CHARS] [-w CHARS] [file]");
}

static int should_print_group(unsigned long long count, const UniqOptions *options) {
    if (options->duplicates_only) {
        return count > 1ULL;
    }

    if (options->unique_only) {
        return count == 1ULL;
    }

    return 1;
}

static int emit_group(ToolOutputBuffer *output, const char *line, size_t length,
                      unsigned long long count, const UniqOptions *options) {
    if (!should_print_group(count, options)) {
        return 0;
    }

    if (options->count_only) {
        if (tool_output_buffer_write_uint(output, count) != 0 || tool_output_buffer_write_char(output, ' ') != 0) {
            return -1;
        }
    }

    return tool_output_buffer_write(output, line, length + 1U);
}

static size_t skip_compare_prefix(const char *line, size_t length, const UniqOptions *options) {
    size_t i = 0;
    unsigned long long fields = options->skip_fields;
    while (fields && i < length) {
        while (i < length && rt_is_space(line[i])) ++i;
        while (i < length && !rt_is_space(line[i])) ++i;
        --fields;
    }
    return options->skip_chars >= length - i ? length : i + (size_t)options->skip_chars;
}

static int keys_match(const char *a, const char *b, size_t length, int fold) {
    if (!fold) return !memcmp(a, b, length);
    for (size_t i = 0; i < length; ++i) {
        if (a[i] != b[i] && tool_ascii_tolower(a[i]) != tool_ascii_tolower(b[i])) return 0;
    }
    return 1;
}

static int uniq_stream(int fd, const char *path, const UniqOptions *options) {
    ToolByteBuffer input = {0};
    ToolOutputBuffer output;
    unsigned char delimiter = options->zero_terminated ? 0 : '\n';
    size_t previous = 0, previous_len = 0, key = 0, key_len = 0, start = 0;
    unsigned long long count = 0;
    int result = -1;
    tool_output_buffer_init(&output, 1);
    for (;;) {
        if (input.capacity == input.size && tool_byte_buffer_reserve_extra(&input, UNIQ_READ_SIZE)) {
            tool_write_error("uniq", "cannot grow record buffer", 0);
            goto done;
        }
        char *data = (char *)input.data;
        size_t pos = input.size;
        size_t available = input.capacity - pos;
        long n = platform_read(fd, data + pos, available < UNIQ_READ_SIZE ? available : UNIQ_READ_SIZE);
        if (n < 0) {
            tool_write_error("uniq", "read error on ", path);
            goto done;
        }
        input.size += (size_t)n;
        if (!n && start < pos) data[input.size++] = (char)delimiter;
        while (pos < input.size) {
            pos += rt_find_byte(data + pos, input.size - pos, delimiter);
            if (pos == input.size) break;
            size_t length = pos - start;
            size_t offset = start + skip_compare_prefix(data + start, length, options);
            size_t width = pos - offset;
            if (options->max_chars && width > options->max_chars) width = (size_t)options->max_chars;
            if (count && width == key_len && keys_match(data + key, data + offset, width, options->ignore_case)) {
                ++count;
            } else {
                if (count && emit_group(&output, data + previous, previous_len, count, options)) goto write_error;
                previous = start;
                previous_len = length;
                key = offset;
                key_len = width;
                count = 1;
            }
            start = ++pos;
        }
        if (!n) {
            if (count && emit_group(&output, data + previous, previous_len, count, options)) goto write_error;
            if (tool_output_buffer_flush(&output)) goto write_error;
            result = 0;
            break;
        }
        /* Retain only the first record of the group and the unfinished tail.
           Offsets stay valid across a buffer reallocation. */
        if (count) {
            size_t keep = previous_len + 1U;
            if (previous) memmove(data, data + previous, keep);
            key -= previous;
            previous = 0;
            if (start != keep) memmove(data + keep, data + start, input.size - start);
            input.size -= start - keep;
            start = keep;
        }
    }
    goto done;
write_error:
    tool_write_error("uniq", "write error", 0);
done:
    tool_byte_buffer_free(&input);
    return result;
}

int main(int argc, char **argv) {
    UniqOptions options;
    int argi = 1;
    int exit_code = 0;

    rt_memset(&options, 0, sizeof(options));

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *flag = argv[argi] + 1;

        if (argv[argi][1] == '-' && argv[argi][2] == '\0') {
            argi += 1;
            break;
        }

        if (rt_strcmp(argv[argi], "-f") == 0 || rt_strcmp(argv[argi], "-s") == 0 || rt_strcmp(argv[argi], "-w") == 0) {
            unsigned long long value = 0ULL;
            if (argi + 1 >= argc || tool_parse_uint_arg(argv[argi + 1], &value, "uniq", "value") != 0) {
                print_usage(argv[0]);
                return 1;
            }
            if (argv[argi][1] == 'f') {
                options.skip_fields = value;
            } else if (argv[argi][1] == 's') {
                options.skip_chars = value;
            } else {
                options.max_chars = value;
            }
            argi += 2;
            continue;
        }

        while (*flag != '\0') {
            if (*flag == 'c') {
                options.count_only = 1;
            } else if (*flag == 'd') {
                options.duplicates_only = 1;
            } else if (*flag == 'u') {
                options.unique_only = 1;
            } else if (*flag == 'i') {
                options.ignore_case = 1;
            } else if (*flag == 'z') {
                options.zero_terminated = 1;
            } else {
                print_usage(argv[0]);
                return 1;
            }
            flag += 1;
        }

        argi += 1;
    }

    if (argc - argi > 1) {
        print_usage(argv[0]);
        return 1;
    }

    if (argi == argc) {
        return uniq_stream(0, "stdin", &options) == 0 ? 0 : 1;
    }

    {
        int fd;
        int should_close;

        if (tool_open_input(argv[argi], &fd, &should_close) != 0) {
            tool_write_error("uniq", "cannot open ", argv[argi]);
            return 1;
        }

        if (uniq_stream(fd, argv[argi], &options) != 0) exit_code = 1;

        tool_close_input(fd, should_close);
    }

    return exit_code;
}
