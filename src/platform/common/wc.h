#ifndef NEWOS_PLATFORM_COMMON_WC_H
#define NEWOS_PLATFORM_COMMON_WC_H

#include <stddef.h>

#define PLATFORM_WC_BLOCK_SIZE 65536U

typedef struct {
    unsigned long long lines;
    unsigned long long words;
    int in_word;
} WcTextCounts;

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__NCC_NEON__)) && !defined(NEWOS_WC_DISABLE_NEON)
#include "../../arch/aarch64/wc.h"
#define NEWOS_WC_NEON 1
#elif defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(NEWOS_WC_DISABLE_SSE2)
#include "../../arch/x86_64/scan.h"
#define NEWOS_WC_SSE2 1
#endif

static inline size_t platform_wc_newlines(const unsigned char *data, size_t length) {
    size_t count = 0U;
    size_t i = 0U;
#if defined(NEWOS_WC_NEON)
    i = length - length % 16U;
    count = aarch64_wc_newlines(data, i);
#elif defined(NEWOS_WC_SSE2)
    i = length - length % 16U;
    count = x86_count_byte(data, i, '\n');
#endif
    for (; i < length; ++i) count += data[i] == '\n';
    return count;
}

/* Process at most one block. Width scans also stop before control bytes. */
static inline size_t platform_wc_ascii(const unsigned char *data, size_t length,
                                       int words, int printable, WcTextCounts *counts) {
    size_t i = 0U;
    unsigned int first = printable ? ' ' : 0U;
    unsigned int limit = printable ? 0x7fU - ' ' : 0x80U;
#if defined(NEWOS_WC_NEON)
    if (length >= 16U) i = aarch64_wc_ascii(data, length, words, printable, counts);
#endif
    for (; i < length; ++i) {
        unsigned char ch = data[i];
        if (ch - first >= limit) break;
        counts->lines += ch == '\n';
        if (words) {
            int word = ch != ' ' && (ch < '\t' || ch > '\r');
            counts->words += word && !counts->in_word;
            counts->in_word = word;
        }
    }
    return i;
}

#endif
