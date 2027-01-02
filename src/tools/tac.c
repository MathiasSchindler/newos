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

static int read_block(int fd, unsigned char *buffer, size_t pos, size_t n) {
    if (platform_seek(fd, (long long)pos, PLATFORM_SEEK_SET) < 0) return -1;
    while (n) {
        long got = platform_read(fd, buffer, n);
        if (got <= 0) return -1;
        buffer += got;
        n -= (size_t)got;
    }
    return 0;
}

/* Use the scan buffer first. Only a record crossing a block boundary needs
   a forward read, even if it is much larger than the buffer. */
static int write_record(int fd, ToolOutputBuffer *out, const unsigned char *buffer,
                        size_t base, size_t limit, size_t start, size_t end) {
    size_t stop = end < limit ? end : limit;
    if (tool_output_buffer_write(out, (const char *)buffer + (start - base), stop - start)) return -1;
    while (stop < end) {
        unsigned char extra[8192];
        size_t n = end - stop;
        if (n > sizeof(extra)) n = sizeof(extra);
        if (read_block(fd, extra, stop, n) || tool_output_buffer_write(out, (const char *)extra, n)) return -1;
        stop += n;
    }
    return 0;
}

static int reverse_records(int fd, const TacOptions *options, const unsigned char *stream,
                           size_t begin, size_t end) {
    static ToolOutputBuffer out;
    static unsigned char block[65536];
    const unsigned char *buffer = stream ? stream : block;
    size_t n = options->separator_len;
    size_t base = begin, limit = end, pos = end;
    int first = 1, terminated = 0;
    tool_output_buffer_init(&out, 1);
    do {
        if (!stream) {
            limit = pos;
            base = pos - begin > sizeof(block) ? pos - sizeof(block) : begin;
            if (read_block(fd, block, base, limit - base)) return -1;
        }
        if (first) {
            terminated = pos - base >= n && !memcmp(buffer + (pos - base - n), options->separator, n);
            if (terminated) pos -= n;
            first = 0;
        }
        while (pos - base >= n) {
            size_t local = pos - base;
            if (buffer[local - 1] != (unsigned char)options->separator[n - 1] ||
                (n > 1 && memcmp(buffer + local - n, options->separator, n))) {
                --pos;
                continue;
            }
            if (write_record(fd, &out, buffer, base, limit, pos, end)) return -1;
            end = pos;
            pos -= n;
            if (!terminated && !(n == 1 && options->separator[0] == '\n')) {
                if (tool_output_buffer_write(&out, options->separator, n)) return -1;
                end -= n;
            }
        }
    } while (base > begin);
    if (write_record(fd, &out, buffer, base, limit, begin, end)) return -1;
    return tool_output_buffer_flush(&out);
}

static int tac_file(const char *path, const TacOptions *options) {
    int fd, close_fd, rc = -1;
    ToolByteBuffer stream = {0};
    if (tool_open_input(path, &fd, &close_fd)) {
        tool_write_error("tac", "cannot open ", path);
        return 1;
    }
    long long begin = platform_seek(fd, 0, PLATFORM_SEEK_CUR);
    long long end = begin < 0 ? -1 : platform_seek(fd, 0, PLATFORM_SEEK_END);
    if (end > 0) {
        rc = end <= begin ? 0 : reverse_records(fd, options, 0, (size_t)begin, (size_t)end);
        if (!close_fd && platform_seek(fd, end, PLATFORM_SEEK_SET) < 0) rc = -1;
    } else {
        for (;;) {
            if (tool_byte_buffer_reserve_extra(&stream, 8192)) break;
            long n = platform_read(fd, stream.data + stream.size, stream.capacity - stream.size);
            if (n < 0) break;
            if (!n) {
                rc = reverse_records(fd, options, stream.data, 0, stream.size);
                break;
            }
            stream.size += (size_t)n;
        }
        tool_byte_buffer_free(&stream);
    }
    tool_close_input(fd, close_fd);
    if (rc) tool_write_error("tac", "cannot reverse ", path);
    return rc != 0;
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
