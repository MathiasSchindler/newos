#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef struct {
    char bytes[4];
    size_t length;
} Delimiter;

typedef struct {
    Delimiter *delimiters;
    size_t count;
    char terminator;
    ToolOutputBuffer output;
    ToolByteBuffer line;
} Paste;

enum { READ_ERROR = -2, WRITE_ERROR = -1 };

static int parse_delimiters(Paste *paste, const char *text) {
    size_t length = rt_strlen(text);
    if (!length) return -1;
    paste->delimiters = rt_malloc_array(length, sizeof(Delimiter));
    if (!paste->delimiters) return -1;
    for (size_t i = 0; i < length;) {
        Delimiter *d = &paste->delimiters[paste->count++];
        if (text[i] == '\\' && i + 1U < length) {
            char ch = text[++i];
            if (ch == '0') {
                d->length = 0;
                ++i;
                continue;
            }
            if ((unsigned char)ch < 128U) {
                const char *escapes = "tnrbfv";
                size_t j = 0;
                while (escapes[j] && escapes[j] != ch) ++j;
                d->bytes[0] = escapes[j] ? "\t\n\r\b\f\v"[j] : ch;
                d->length = 1;
                ++i;
                continue;
            }
        }
        size_t start = i;
        unsigned int cp;
        if (rt_utf8_decode(text, length, &i, &cp)) i = start + 1U;
        d->length = i - start;
        memcpy(d->bytes, text + start, d->length);
    }
    return 0;
}

static int separator(Paste *paste, size_t *index) {
    const Delimiter *d = &paste->delimiters[*index];
    if (++*index == paste->count) *index = 0;
    return tool_output_buffer_write(&paste->output, d->bytes, d->length);
}

/* Borrow complete buffered records. Flush pending output before a refill
   can block on a pipe, including when a chunk ends mid-record. */
static int next_line(Paste *paste, ToolRecordReader *reader, const char *path,
                     const char **text, size_t *size) {
    if (reader->eof) return 0;
    long start = reader->chunk_pos;
    for (long i = start; i < reader->chunk_len; ++i) {
        if (reader->chunk[i] == reader->delimiter) {
            *text = reader->chunk + start;
            *size = (size_t)(i - start);
            reader->chunk_pos = i + 1;
            return 1;
        }
    }
    if (tool_output_buffer_flush(&paste->output)) return WRITE_ERROR;
    int more;
    if (tool_record_reader_next_buffer(reader, &paste->line, &more)) {
        tool_write_error("paste", "cannot read record from ", path);
        return READ_ERROR;
    }
    *text = (const char *)paste->line.data;
    *size = paste->line.size;
    return more;
}

static int serial(Paste *paste, int count, char **paths) {
    ToolRecordReader reader;
    int status = 0;
    for (int i = 0; i < count; ++i) {
        int fd, close_input;
        if (tool_open_input(paths[i], &fd, &close_input)) {
            tool_write_error("paste", "cannot open ", paths[i]);
            status = 1;
            continue;
        }
        tool_record_reader_init(&reader, fd, paste->terminator);
        size_t index = 0;
        int started = 0;
        for (;;) {
            const char *text;
            size_t size;
            int more = next_line(paste, &reader, paths[i], &text, &size);
            if (more == READ_ERROR) {
                status = 1;
                break;
            }
            if (!more) break;
            if (more < 0 || (started && separator(paste, &index)) ||
                tool_output_buffer_write(&paste->output, text, size)) {
                tool_close_input(fd, close_input);
                return WRITE_ERROR;
            }
            started = 1;
        }
        tool_close_input(fd, close_input);
        if (started && tool_output_buffer_write_char(&paste->output, paste->terminator)) return WRITE_ERROR;
    }
    return status;
}

static int parallel(Paste *paste, int count, char **paths) {
    int files = 0;
    for (int i = 0; i < count; ++i) if (!tool_path_is_dash(paths[i])) ++files;
    ToolRecordReader *readers = rt_malloc_array((size_t)files + (files < count), sizeof(*readers));
    ToolRecordReader **inputs = rt_malloc_array((size_t)count, sizeof(*inputs));
    int opened = 0, status = 0;
    if (!inputs || !readers) {
        tool_write_error("paste", "out of memory", 0);
        status = 1;
        goto done;
    }
    /* All '-' columns share a single read-ahead buffer. */
    if (files < count) tool_record_reader_init(&readers[files], 0, paste->terminator);
    for (int i = 0; i < count; ++i) {
        if (tool_path_is_dash(paths[i])) {
            inputs[i] = &readers[files];
            continue;
        }
        int fd = platform_open_read(paths[i]);
        if (fd < 0) {
            tool_write_error("paste", "cannot open ", paths[i]);
            status = 1;
            goto done;
        }
        inputs[i] = &readers[opened++];
        tool_record_reader_init(inputs[i], fd, paste->terminator);
    }
    for (;;) {
        size_t index = 0;
        int any = 0;
        for (int i = 0; i < count; ++i) {
            const char *text;
            size_t size;
            int more = next_line(paste, inputs[i], paths[i], &text, &size);
            if (more < 0) {
                status = more == READ_ERROR ? 1 : WRITE_ERROR;
                goto done;
            }
            if (!more && !any) continue;
            /* Defer leading empty columns until we know a row exists. */
            int missing = any ? 1 : i;
            while (missing-- > 0)
                if (separator(paste, &index)) goto write_error;
            any = 1;
            if (more && tool_output_buffer_write(&paste->output, text, size)) goto write_error;
        }
        if (!any) break;
        if (tool_output_buffer_write_char(&paste->output, paste->terminator)) goto write_error;
    }
    goto done;
write_error:
    status = WRITE_ERROR;
done:
    for (int i = 0; i < opened; ++i) (void)platform_close(readers[i].fd);
    rt_free(readers);
    rt_free(inputs);
    return status;
}

int main(int argc, char **argv) {
    int i = 1, serial_mode = 0;
    const char *delims = "\t";
    Paste paste;
    paste.terminator = '\n';
    paste.count = 0;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *p = argv[i++];
        if (!rt_strcmp(p, "--")) break;
        if (!rt_strcmp(p, "--help")) { tool_write_usage("paste", "[-sz] [-d DELIMS] [FILE ...]"); return 0; }
        if (!rt_strcmp(p, "--serial")) p = "-s";
        if (!rt_strcmp(p, "--zero-terminated")) p = "-z";
        if (!rt_strcmp(p, "--delimiters")) p = "-d";
        if (tool_starts_with(p, "--delimiters=")) { delims = p + 13; continue; }
        for (++p; *p; ++p) {
            if (*p == 's') serial_mode = 1;
            else if (*p == 'z') paste.terminator = 0;
            else if (*p == 'd' && (p[1] || i < argc)) {
                delims = p[1] ? p + 1 : argv[i++];
                break;
            } else {
                tool_write_usage("paste", "[-sz] [-d DELIMS] [FILE ...]");
                return 1;
            }
        }
    }
    if (parse_delimiters(&paste, delims)) {
        tool_write_error("paste", *delims ? "cannot allocate delimiters" : "empty delimiter list", 0);
        return 1;
    }
    tool_byte_buffer_init(&paste.line);
    tool_output_buffer_init(&paste.output, 1);
    char *standard = "-";
    char **paths = i == argc ? &standard : argv + i;
    int count = i == argc ? 1 : argc - i;
    int status = serial_mode ? serial(&paste, count, paths) : parallel(&paste, count, paths);
    if (status == WRITE_ERROR || tool_output_buffer_flush(&paste.output)) {
        tool_write_error("paste", "write error", 0);
        status = 1;
    }
    tool_byte_buffer_free(&paste.line);
    rt_free(paste.delimiters);
    return status;
}
