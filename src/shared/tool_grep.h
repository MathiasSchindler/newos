#ifndef NEWOS_TOOL_GREP_H
#define NEWOS_TOOL_GREP_H

#include "platform.h"
#include "runtime.h"
#include "../platform/common/grep.h"

#define TOOL_GREP_READ_SIZE 65536U

typedef struct {
    const char *needle;
    size_t length;
    unsigned char skip[256];
} ToolLiteral;

/* Saturating large shifts is safe; only the final 255 bytes can shorten them. */
static void tool_literal_init(ToolLiteral *search, const char *needle, size_t length) {
    search->needle = needle;
    search->length = length;
    size_t shift = length < 255U ? length : 255U;
    rt_memset(search->skip, (int)shift, sizeof(search->skip));
    for (size_t i = length - shift; i + 1 < length; ++i)
        search->skip[(unsigned char)needle[i]] = (unsigned char)(length - 1 - i);
}

/* Nonempty literals only: zero means no match. */
static size_t tool_literal_end(const void *context, const char *data, size_t length, size_t pos) {
    const ToolLiteral *search = context;
    const char *needle = search->needle;
    size_t n = search->length;
    if (n > length - pos) return 0;
    if (n <= 16) {
        unsigned int misses = 0;
        while (pos <= length - n) {
            size_t skipped = platform_grep_candidate(data + pos, length - n - pos + 1, needle, n);
            pos += skipped;
            if (pos > length - n) return 0;
            if (n == 1 || !memcmp(data + pos + 1, needle + 1, n - 1)) return pos + n;
            ++pos;
            /* Switch to the skip table when the candidate filter is too dense. */
            if (skipped >= n) misses = 0;
            if (n > 4 && ++misses == 4) break;
        }
    }
    while (pos <= length - n) {
        unsigned char last = (unsigned char)data[pos + n - 1];
        if (last == (unsigned char)needle[n - 1] && !memcmp(data + pos, needle, n - 1)) return pos + n;
        pos += search->skip[last];
    }
    return 0;
}

typedef size_t (*ToolLiteralEnd)(const void *, const char *, size_t, size_t);

/* The caller supplies newline-free patterns and space for longest - 1 bytes
   before input to keep read alignment constant. Keep only a possible partial
   match, or skip to the next newline when a matching line spans reads.
   Return 1 for binary input, -1 for a read failure, 0 otherwise. */
static int tool_count_literal_lines(int fd, char *input, size_t longest,
                                    ToolLiteralEnd find_end, const void *context, int quiet, int fold_ascii,
                                    unsigned long long *count) {
    size_t carry = 0, overlap = longest - 1U;
    int pending = 0;
    for (;;) {
        long got = platform_read(fd, input, TOOL_GREP_READ_SIZE);
        if (got < 0) return -1;
        if (!got) break;
        if (fold_ascii) platform_grep_lower_ascii(input, (size_t)got);
        const char *chunk = input - carry;
        size_t length = carry + (size_t)got;
        size_t valid = rt_find_byte(chunk, length, 0);
        size_t pos = 0;
        while (pos < valid) {
            if (!pending) {
                size_t end = find_end(context, chunk, valid, pos);
                if (!end) break;
                pending = 1;
                pos = end;
            }
            if (pos < valid && chunk[pos] != '\n') pos += rt_find_byte(chunk + pos, valid - pos, '\n');
            if (pos == valid) break;
            *count += 1;
            if (quiet) return 0;
            pending = 0;
            ++pos;
        }
        if (valid < length) return 1;
        carry = pending ? 0 : (length - pos < overlap ? length - pos : overlap);
        if (carry) memmove(input - carry, chunk + length - carry, carry);
    }
    if (pending) *count += 1;
    return 0;
}

#endif
