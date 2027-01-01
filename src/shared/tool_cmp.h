#ifndef NEWOS_TOOL_CMP_H
#define NEWOS_TOOL_CMP_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/wc.h"

typedef struct {
    unsigned long long skip[2], limit;
    int silent, list;
} ToolCmpOptions;

typedef struct {
    int fd, close;
    size_t pos, end;
    unsigned char bytes[32768];
} CmpInput;

static int cmp_skip(CmpInput *in, unsigned long long n) {
    if (n && n <= 0x7fffffffffffffffULL &&
        platform_seek(in->fd, (long long)n, PLATFORM_SEEK_CUR) >= 0) return 0;
    while (n) {
        long got = platform_read(in->fd, in->bytes, n < sizeof(in->bytes) ? (size_t)n : sizeof(in->bytes));
        if (got <= 0) return got < 0 ? -1 : 0;
        n -= (size_t)got;
    }
    return 0;
}

static int cmp_octal(ToolOutputBuffer *out, unsigned char byte) {
    char octal[4];
    size_t pos = sizeof(octal);
    do {
        octal[--pos] = (char)('0' + (byte & 7U));
        byte >>= 3U;
    } while (byte);
    octal[--pos] = ' ';
    return tool_output_buffer_write(out, octal + pos, sizeof(octal) - pos);
}

static int tool_cmp_files(char **paths, const ToolCmpOptions *options) {
    CmpInput inputs[2];
    ToolOutputBuffer out;
    unsigned long long left = options->limit, byte = 1, line = 1;
    int opened = 0, status = 0;
    tool_output_buffer_init(&out, 1);
    for (; opened < 2; ++opened) {
        CmpInput *in = &inputs[opened];
        in->pos = in->end = 0;
        if (tool_open_input(paths[opened], &in->fd, &in->close)) {
            tool_write_error("cmp", "cannot open ", paths[opened]);
            status = 2;
            goto done;
        }
    }
    if (options->silent && inputs[0].close && inputs[1].close && left &&
        !options->skip[0] && !options->skip[1]) {
        long long size[2];
        for (int i = 0; i < 2; ++i) {
            size[i] = platform_seek(inputs[i].fd, 0, PLATFORM_SEEK_END);
            if (size[i] > 0 && platform_seek(inputs[i].fd, 0, PLATFORM_SEEK_SET) != 0) goto read_error;
        }
        /* A reported size of zero is not reliable for virtual files. */
        if (size[0] > 0 && size[1] > 0 && size[0] != size[1] &&
            (unsigned long long)(size[0] < size[1] ? size[0] : size[1]) < left) {
            status = 1;
            goto done;
        }
    }
    for (int i = 0; i < 2; ++i)
        if (cmp_skip(&inputs[i], options->skip[i])) goto read_error;
    while (left) {
        const unsigned char *p[2];
        size_t available[2];
        for (int i = 0; i < 2; ++i) {
            CmpInput *in = &inputs[i];
            if (in->pos == in->end) {
                size_t want = left < sizeof(in->bytes) ? (size_t)left : sizeof(in->bytes);
                long got = platform_read(in->fd, in->bytes, want);
                if (got < 0) goto read_error;
                in->pos = 0;
                in->end = (size_t)got;
            }
            available[i] = in->end - in->pos;
            p[i] = in->bytes + in->pos;
        }
        size_t n = available[0] < available[1] ? available[0] : available[1];
        if (!n) {
            if (available[0] != available[1]) {
                status = 1;
                if (!options->silent && (tool_output_buffer_write_cstr(&out, "cmp: EOF on ") ||
                    tool_output_buffer_write_cstr(&out, paths[available[0] ? 1 : 0]) ||
                    tool_output_buffer_write_char(&out, '\n'))) goto write_error;
            }
            break;
        }
        if (!memcmp(p[0], p[1], n)) {
            if (!options->silent && !options->list) line += platform_wc_newlines(p[0], n);
        } else if (options->silent) {
            status = 1;
            break;
        } else {
            for (size_t j = 0; j < n; ++j) {
                if (p[0][j] != p[1][j]) {
                    status = 1;
                    if (!options->list) {
                        if (tool_output_buffer_write_cstr(&out, "cmp: files differ at byte ") ||
                            tool_output_buffer_write_uint(&out, byte + j) ||
                            tool_output_buffer_write_cstr(&out, ", line ") ||
                            tool_output_buffer_write_uint(&out, line) ||
                            tool_output_buffer_write_char(&out, '\n')) goto write_error;
                        goto flush;
                    }
                    if (tool_output_buffer_write_uint(&out, byte + j) || cmp_octal(&out, p[0][j]) ||
                        cmp_octal(&out, p[1][j]) || tool_output_buffer_write_char(&out, '\n')) goto write_error;
                }
                if (!options->list && p[0][j] == '\n') ++line;
            }
        }
        /* Short reads are independent: retain the unconsumed suffix. */
        inputs[0].pos += n;
        inputs[1].pos += n;
        byte += n;
        left -= n;
    }
flush:
    if (tool_output_buffer_flush(&out)) goto write_error;
    goto done;
read_error:
    tool_write_error("cmp", "read error", 0);
    status = 2;
    goto done;
write_error:
    tool_write_error("cmp", "write error", 0);
    status = 2;
done:
    for (int i = 0; i < opened; ++i) tool_close_input(inputs[i].fd, inputs[i].close);
    return status;
}

#endif
