#ifndef NEWOS_TOOL_WC_H
#define NEWOS_TOOL_WC_H

#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/wc.h"

static int tool_wc_count_raw(int fd, unsigned long long *bytes, unsigned long long *lines) {
    char buffer[PLATFORM_WC_BLOCK_SIZE];
    for (;;) {
        long n = platform_read(fd, buffer, sizeof(buffer));
        if (n <= 0) return n < 0 ? -1 : 0;
        *bytes += (unsigned long long)n;
        if (lines) {
            *lines += platform_wc_newlines((const unsigned char *)buffer, (size_t)n);
        } else if (*bytes == sizeof(buffer)) {
            /* Read first so directories and virtual files aren't mistaken for
               empty files. Pipes and other nonseekable streams keep scanning. */
            long long current = platform_seek(fd, 0, PLATFORM_SEEK_CUR);
            if (current > 0) {
                long long end = platform_seek(fd, 0, PLATFORM_SEEK_END);
                if (end >= current) {
                    *bytes += (unsigned long long)(end - current);
                    return 0;
                }
                if (end >= 0 && platform_seek(fd, current, PLATFORM_SEEK_SET) != current) return -1;
            }
        }
    }
}

static int tool_wc_write_row(int fd, unsigned int flags, const unsigned long long *values, const char *name) {
    char row[5 * 21 + 1];
    size_t used = 0;
    for (; flags; flags >>= 1, ++values) {
        if (!(flags & 1U)) continue;
        if (used) row[used++] = ' ';
        if (name) {
            for (size_t n = tool_count_decimal_digits(*values); n < 7U; ++n) row[used++] = ' ';
        }
        used += rt_unsigned_to_string(*values, row + used, sizeof(row) - used);
    }
    row[used++] = name ? ' ' : '\n';
    if (rt_write_all(fd, row, used)) return -1;
    return name ? rt_write_line(fd, name) : 0;
}

#endif
