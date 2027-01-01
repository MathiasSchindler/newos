#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define TAIL_IO_BUFFER_SIZE 8192
#define TAIL_MAX_FOLLOW_FILES 32

typedef enum {
    TAIL_MODE_LINES,
    TAIL_MODE_BYTES
} TailMode;

typedef enum {
    TAIL_COUNT_LAST,
    TAIL_COUNT_FROM_START
} TailCountStyle;

typedef struct {
    TailMode mode;
    TailCountStyle style;
    unsigned long long count;
    int quiet;
    int verbose;
    int follow;
    int follow_name;
} TailOptions;

typedef struct {
    const char *path;
    int fd;
    int should_close;
    unsigned long long offset;
    unsigned long long inode;
} TailFollowState;

static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-n [+|-]COUNT | -c [+|-]COUNT] [-fFqv] [file ...]");
}

static int parse_count_value(const char *value_text, TailCountStyle *style_out, unsigned long long *count_out) {
    TailCountStyle style = TAIL_COUNT_LAST;

    if (value_text == 0 || value_text[0] == '\0') {
        tool_write_error("tail", "invalid ", "count");
        return -1;
    }

    if (value_text[0] == '+') {
        style = TAIL_COUNT_FROM_START;
        value_text += 1;
    } else if (value_text[0] == '-') {
        value_text += 1;
    }

    if (tool_parse_uint_arg(value_text, count_out, "tail", "count") != 0) {
        return -1;
    }

    *style_out = style;
    return 0;
}


static int parse_options(int argc, char **argv, TailOptions *options, int *arg_index_out) {
    int arg_index = 1;

    options->mode = TAIL_MODE_LINES;
    options->style = TAIL_COUNT_LAST;
    options->count = 10ULL;
    options->quiet = 0;
    options->verbose = 0;
    options->follow = 0;
    options->follow_name = 0;

    while (arg_index < argc && argv[arg_index][0] == '-' && argv[arg_index][1] != '\0') {
        const char *arg = argv[arg_index];
        const char *flag;

        if (rt_strcmp(arg, "--") == 0) {
            arg_index += 1;
            break;
        }

        if (rt_strcmp(arg, "-n") == 0 || rt_strcmp(arg, "-c") == 0) {
            if (arg_index + 1 >= argc || parse_count_value(argv[arg_index + 1], &options->style, &options->count) != 0) {
                return -1;
            }
            options->mode = (arg[1] == 'c') ? TAIL_MODE_BYTES : TAIL_MODE_LINES;
            arg_index += 2;
            continue;
        }

        if ((arg[1] == 'n' || arg[1] == 'c') && arg[2] != '\0') {
            if (parse_count_value(arg + 2, &options->style, &options->count) != 0) {
                return -1;
            }
            options->mode = (arg[1] == 'c') ? TAIL_MODE_BYTES : TAIL_MODE_LINES;
            arg_index += 1;
            continue;
        }

        if (tool_text_is_decimal(arg + 1)) {
            options->mode = TAIL_MODE_LINES;
            options->style = TAIL_COUNT_LAST;
            if (tool_parse_uint_arg(arg + 1, &options->count, "tail", "count") != 0) {
                return -1;
            }
            arg_index += 1;
            continue;
        }

        flag = arg + 1;
        while (*flag != '\0') {
            if (*flag == 'q') {
                options->quiet = 1;
                options->verbose = 0;
            } else if (*flag == 'v') {
                options->verbose = 1;
                options->quiet = 0;
            } else if (*flag == 'f') {
                options->follow = 1;
            } else if (*flag == 'F') {
                options->follow = 1;
                options->follow_name = 1;
            } else {
                return -1;
            }
            flag += 1;
        }

        arg_index += 1;
    }

    *arg_index_out = arg_index;
    return 0;
}

typedef struct TailBlock {
    struct TailBlock *next;
    size_t used, units;
    char data[TAIL_IO_BUFFER_SIZE];
} TailBlock;

static int print_pipe_tail(int fd, const TailOptions *options) {
    TailBlock *first = 0, *last = 0;
    unsigned long long units = 0;
    int lines = options->mode == TAIL_MODE_LINES;
    int status = -1;

    for (;;) {
        char chunk[TAIL_IO_BUFFER_SIZE];
        long n = platform_read(fd, chunk, sizeof(chunk));
        if (n < 0) goto done;
        if (!n) break;
        if (!options->count) continue;
        if (!last || (size_t)n > sizeof(last->data) - last->used) {
            TailBlock *block = rt_malloc(sizeof(*block));
            if (!block) goto done;
            block->next = 0;
            block->used = block->units = 0;
            if (last) last->next = block;
            else first = block;
            last = block;
        }
        memcpy(last->data + last->used, chunk, (size_t)n);
        last->used += (size_t)n;
        size_t added = (size_t)n;
        if (lines) {
            added = 0;
            for (long i = 0; i < n; ++i) added += chunk[i] == '\n';
        }
        units += added;
        last->units += added;
        /* Keep the block containing the start of a line spanning two reads. */
        while (units - first->units > options->count) {
            TailBlock *old = first;
            units -= old->units;
            first = old->next;
            rt_free(old);
        }
    }
    if (lines && last && last->data[last->used - 1] != '\n') ++units;
    unsigned long long skip = units > options->count ? units - options->count : 0;
    for (TailBlock *block = first; block; block = block->next) {
        size_t start = 0;
        if (skip && skip > block->units) {
            skip -= block->units;
            continue;
        }
        if (lines) {
            while (skip) {
                if (block->data[start++] == '\n') --skip;
            }
        } else {
            start = (size_t)skip;
            skip = 0;
        }
        if (rt_write_all(1, block->data + start, block->used - start)) goto done;
    }
    status = 0;
done:
    while (first) {
        TailBlock *next = first->next;
        rt_free(first);
        first = next;
    }
    return status;
}

static int stream_to_stdout(int fd, unsigned long long *offset_out) {
    char buffer[TAIL_IO_BUFFER_SIZE];
    long bytes_read;
    unsigned long long offset = offset_out != 0 ? *offset_out : 0ULL;

    while ((bytes_read = platform_read(fd, buffer, sizeof(buffer))) > 0) {
        if (rt_write_all(1, buffer, (size_t)bytes_read) != 0) {
            return -1;
        }
        offset += (unsigned long long)bytes_read;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }

    return bytes_read < 0 ? -1 : 0;
}

static int print_seekable_tail_bytes(int fd, long long start, long long end, unsigned long long byte_limit, unsigned long long *offset_out) {
    unsigned long long offset;

    if (end < 0) {
        return -1;
    }

    if (byte_limit == 0ULL) {
        if (offset_out != 0) {
            *offset_out = (unsigned long long)end;
        }
        return 0;
    }

    if ((unsigned long long)(end - start) > byte_limit) {
        start = end - (long long)byte_limit;
    }

    if (platform_seek(fd, start, PLATFORM_SEEK_SET) < 0) {
        return -1;
    }

    offset = (unsigned long long)start;
    if (stream_to_stdout(fd, &offset) != 0) {
        return -1;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }
    return 0;
}

static int print_seekable_tail_lines(int fd, long long begin, long long end, unsigned long long line_limit, unsigned long long *offset_out) {
    char buffer[TAIL_IO_BUFFER_SIZE];
    long long scan_end = end;
    long long pos;
    long long start = begin;
    unsigned long long lines_seen = 0ULL;
    unsigned long long offset;

    if (end < 0) {
        return -1;
    }

    if (line_limit == 0ULL || end == 0LL) {
        if (offset_out != 0) {
            *offset_out = (unsigned long long)end;
        }
        return 0;
    }

    if (platform_seek(fd, end - 1LL, PLATFORM_SEEK_SET) >= 0) {
        long bytes_read = platform_read(fd, buffer, 1U);
        if (bytes_read == 1 && buffer[0] == '\n') {
            scan_end -= 1LL;
        }
    }

    pos = scan_end;
    while (pos > begin) {
        size_t chunk_size = (size_t)(pos - begin);
        if (chunk_size > sizeof(buffer)) chunk_size = sizeof(buffer);
        long bytes_read;
        size_t i;

        pos -= (long long)chunk_size;
        if (platform_seek(fd, pos, PLATFORM_SEEK_SET) < 0) {
            return -1;
        }

        bytes_read = platform_read(fd, buffer, chunk_size);
        if (bytes_read != (long)chunk_size) {
            return -1;
        }

        for (i = (size_t)bytes_read; i > 0U; --i) {
            if (buffer[i - 1U] == '\n') {
                lines_seen += 1ULL;
                if (lines_seen >= line_limit) {
                    start = pos + (long long)i;
                    pos = 0LL;
                    break;
                }
            }
        }
    }

    if (platform_seek(fd, start, PLATFORM_SEEK_SET) < 0) {
        return -1;
    }

    offset = (unsigned long long)start;
    if (stream_to_stdout(fd, &offset) != 0) {
        return -1;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }
    return 0;
}

static int print_from_start_bytes_seekable(int fd, unsigned long long start_byte, unsigned long long *offset_out) {
    unsigned long long offset = 0ULL;
    long long start = 0LL;

    if (start_byte > 1ULL) {
        start = (long long)(start_byte - 1ULL);
    }

    if (platform_seek(fd, start, PLATFORM_SEEK_SET) < 0) {
        return -1;
    }

    offset = (unsigned long long)start;
    if (stream_to_stdout(fd, &offset) != 0) {
        return -1;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }
    return 0;
}

static int print_last(int fd, const TailOptions *options, unsigned long long *offset) {
    long long begin = platform_seek(fd, 0, PLATFORM_SEEK_CUR);
    long long end = begin < 0 ? -1 : platform_seek(fd, 0, PLATFORM_SEEK_END);
    if (end <= 0) {
        /* Some virtual files report zero length but still supply data. */
        if (end == 0 && begin > 0 && platform_seek(fd, begin, PLATFORM_SEEK_SET) < 0) return -1;
        return print_pipe_tail(fd, options);
    }
    if (end <= begin) {
        if (offset) *offset = (unsigned long long)end;
        return 0;
    }
    return options->mode == TAIL_MODE_BYTES
        ? print_seekable_tail_bytes(fd, begin, end, options->count, offset)
        : print_seekable_tail_lines(fd, begin, end, options->count, offset);
}

static void print_header_line(const char *path, int separate) {
    if (separate) {
        rt_write_char(1, '\n');
    }
    rt_write_cstr(1, "==> ");
    rt_write_cstr(1, path);
    rt_write_line(1, " <==");
}

static void close_follow_state(TailFollowState *state) {
    if (state->fd >= 0) {
        tool_close_input(state->fd, state->should_close);
        state->fd = -1;
        state->should_close = 0;
    }
}

static int open_follow_state(TailFollowState *state) {
    PlatformDirEntry info;

    if (tool_open_input(state->path, &state->fd, &state->should_close) != 0) {
        state->fd = -1;
        return -1;
    }

    state->offset = 0ULL;
    state->inode = 0ULL;
    if (rt_strcmp(state->path, "-") != 0 && platform_get_path_info(state->path, &info) == 0) {
        state->inode = info.inode;
    }

    return 0;
}

static int poll_follow_state(TailFollowState *state,
                             const TailOptions *options,
                             int show_header,
                             int *last_output_index,
                             int index) {
    char buffer[4096];
    long bytes_read;
    int made_progress = 0;
    PlatformDirEntry info;

    if (state->fd < 0) {
        if (!options->follow_name) {
            return 0;
        }
        if (open_follow_state(state) == 0) {
            made_progress = 1;
        }
        return made_progress;
    }

    while ((bytes_read = platform_read(state->fd, buffer, sizeof(buffer))) > 0) {
        if (show_header && *last_output_index != index) {
            print_header_line(state->path, *last_output_index >= 0);
            *last_output_index = index;
        }
        if (rt_write_all(1, buffer, (size_t)bytes_read) != 0) {
            return -1;
        }
        state->offset += (unsigned long long)bytes_read;
        made_progress = 1;
    }

    if (bytes_read < 0) {
        return -1;
    }

    if (rt_strcmp(state->path, "-") == 0) {
        return made_progress;
    }

    if (platform_get_path_info(state->path, &info) != 0) {
        if (options->follow_name) {
            close_follow_state(state);
            made_progress = 1;
        }
        return made_progress;
    }

    if (info.size < state->offset) {
        if (platform_seek(state->fd, 0, PLATFORM_SEEK_SET) >= 0) {
            state->offset = 0ULL;
            made_progress = 1;
        }
    }

    if (options->follow_name && state->inode != 0ULL && info.inode != 0ULL && info.inode != state->inode) {
        close_follow_state(state);
        if (open_follow_state(state) == 0) {
            made_progress = 1;
        }
    }

    return made_progress;
}

int main(int argc, char **argv) {
    TailOptions options;
    int arg_index = 1;
    int path_count;
    int i;
    int exit_code = 0;
    int show_header;

    if (parse_options(argc, argv, &options, &arg_index) != 0) {
        print_usage(argv[0]);
        return 1;
    }

    path_count = argc - arg_index;
    show_header = tool_should_print_file_header(options.verbose, options.quiet, path_count);

    if (path_count <= 0) {
        if (options.style == TAIL_COUNT_FROM_START) {
            return ((options.mode == TAIL_MODE_BYTES ? tool_stream_from_byte(0, 1, options.count)
                                                     : tool_stream_from_line(0, 1, options.count)) == 0)
                       ? 0
                       : 1;
        }

        if (!print_last(0, &options, 0)) return 0;
        rt_write_line(2, "tail: cannot read or write tail");
        return 1;
    }

    if (options.follow) {
        TailFollowState states[path_count > 0 ? path_count : 1];
        int state_count = 0;
        int last_output_index = show_header ? (path_count > 0 ? path_count - 1 : -1) : -1;
        int follow_error = 0;

        for (i = arg_index; i < argc; ++i) {
            TailFollowState state;
            PlatformDirEntry info;

            state.path = argv[i];
            state.fd = -1;
            state.should_close = 0;
            state.offset = 0ULL;
            state.inode = 0ULL;

            if (tool_open_input(argv[i], &state.fd, &state.should_close) != 0) {
                if (!options.follow_name) {
                    tool_write_error("tail", "cannot open ", argv[i]);
                    exit_code = 1;
                    continue;
                }
            } else {
                if (rt_strcmp(argv[i], "-") != 0 && platform_get_path_info(argv[i], &info) == 0) {
                    state.inode = info.inode;
                }

                if (show_header) {
                    print_header_line(argv[i], i > arg_index);
                }

                if (options.style == TAIL_COUNT_FROM_START) {
                    int result;

                    if (options.mode == TAIL_MODE_BYTES) {
                        result = print_from_start_bytes_seekable(state.fd, options.count, &state.offset);
                        if (result != 0) {
                            result = tool_stream_from_byte(state.fd, 1, options.count);
                            if (result == 0) {
                                long long end = platform_seek(state.fd, 0, PLATFORM_SEEK_END);
                                if (end >= 0) {
                                    state.offset = (unsigned long long)end;
                                }
                            }
                        }
                    } else {
                        result = tool_stream_from_line(state.fd, 1, options.count);
                        if (result == 0) {
                            long long end = platform_seek(state.fd, 0, PLATFORM_SEEK_END);
                            if (end >= 0) {
                                state.offset = (unsigned long long)end;
                            }
                        }
                    }

                    if (result != 0) {
                        tool_write_error("tail", "read error on ", argv[i]);
                        exit_code = 1;
                    }
                } else if (print_last(state.fd, &options, &state.offset)) {
                    tool_write_error("tail", "I/O error on ", argv[i]);
                    exit_code = 1;
                }
            }

            states[state_count++] = state;
        }

        if (state_count == 0) {
            return exit_code;
        }

        for (;;) {
            int made_progress = 0;

            for (i = 0; i < state_count; ++i) {
                int poll_result = poll_follow_state(&states[i], &options, show_header, &last_output_index, i);
                if (poll_result < 0) {
                    tool_write_error("tail", "read error on ", states[i].path);
                    follow_error = 1;
                    break;
                }
                if (poll_result > 0) {
                    made_progress = 1;
                }
            }

            if (follow_error) {
                exit_code = 1;
                break;
            }

            if (!made_progress) {
                (void)platform_sleep_milliseconds(200ULL);
            }
        }

        for (i = 0; i < state_count; ++i) {
            close_follow_state(&states[i]);
        }

        return exit_code;
    }

    for (i = arg_index; i < argc; ++i) {
        int fd;
        int should_close;
        if (tool_open_input(argv[i], &fd, &should_close) != 0) {
            tool_write_error("tail", "cannot open ", argv[i]);
            exit_code = 1;
            continue;
        }

        if (show_header) {
            print_header_line(argv[i], i > arg_index);
        }

        if (options.style == TAIL_COUNT_FROM_START) {
            int result = (options.mode == TAIL_MODE_BYTES ? print_from_start_bytes_seekable(fd, options.count, 0)
                                                          : tool_stream_from_line(fd, 1, options.count));
            if (result != 0 && options.mode == TAIL_MODE_BYTES) {
                result = tool_stream_from_byte(fd, 1, options.count);
            }
            if (result != 0) {
                tool_write_error("tail", "read error on ", argv[i]);
                exit_code = 1;
            }
        } else if (print_last(fd, &options, 0)) {
            tool_write_error("tail", "I/O error on ", argv[i]);
            exit_code = 1;
        }

        tool_close_input(fd, should_close);
    }

    return exit_code;
}
