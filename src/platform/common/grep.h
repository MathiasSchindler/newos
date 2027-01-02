#ifndef NEWOS_PLATFORM_COMMON_GREP_H
#define NEWOS_PLATFORM_COMMON_GREP_H

#include "runtime.h"

#if defined(__aarch64__) && !defined(__AARCH64EB__) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__NCC_NEON__)) && !defined(NEWOS_GREP_DISABLE_NEON)
#include "../../arch/aarch64/grep.h"
#define NEWOS_GREP_NEON 1
#else
#if defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(NEWOS_GREP_DISABLE_SSE2)
#include "../../arch/x86_64/scan.h"
#define NEWOS_GREP_SSE2 1
#endif
static inline int grep_zero_byte(unsigned long long v) {
    return ((v - 0x0101010101010101ULL) & ~v & 0x8080808080808080ULL) != 0;
}
#endif

/* Stop at either sentinel without reading beyond the supplied span. */
static inline size_t platform_grep_skip(const char *data, size_t n, unsigned char a, unsigned char b) {
    const unsigned char *p = (const unsigned char *)data;
#if defined(NEWOS_GREP_NEON)
    if (n >= 16U) return aarch64_skip_pair(p, n, a, b);
    size_t i = 0;
#else
    size_t i = 0;
    while (n - i >= 8U) {
        unsigned long long v;
#if defined(__GNUC__) || defined(__clang__)
        __builtin_memcpy(&v, p + i, 8U);
#else
        memcpy(&v, p + i, 8U);
#endif
        if (grep_zero_byte(v ^ (0x0101010101010101ULL * a)) ||
            grep_zero_byte(v ^ (0x0101010101010101ULL * b))) break;
        i += 8U;
    }
#endif
    while (i < n && p[i] != a && p[i] != b) ++i;
    return i;
}

static inline void platform_grep_lower_ascii(char *data, size_t length) {
    size_t i = 0;
#if defined(NEWOS_GREP_NEON)
    i = aarch64_lower_ascii((unsigned char *)data, length);
#elif defined(NEWOS_GREP_SSE2)
    i = x86_lower_ascii(data, length);
#endif
    for (; i < length; ++i) {
        if (data[i] >= 'A' && data[i] <= 'Z') data[i] += 'a' - 'A';
    }
}

static inline size_t platform_grep_candidate(const char *data, size_t starts, const char *needle, size_t length) {
#if defined(NEWOS_GREP_NEON)
    if (length > 1) return aarch64_grep_candidate((const unsigned char *)data, starts,
                                                  (const unsigned char *)needle, length - 1);
    return rt_find_byte(data, starts, (unsigned char)*needle);
#elif defined(NEWOS_GREP_SSE2)
    if (length > 1) return x86_literal_candidate(data, starts, needle, length - 1);
    return rt_find_byte(data, starts, (unsigned char)*needle);
#else
    (void)length;
    return platform_grep_skip(data, starts, (unsigned char)*needle, (unsigned char)*needle);
#endif
}

static inline size_t platform_grep_skip_set(const char *data, size_t n, const unsigned char *mask) {
    const unsigned char *p = (const unsigned char *)data;
    size_t i = 0;
#if defined(NEWOS_GREP_NEON)
    i = aarch64_grep_set(p, n, mask);
#endif
    while (i < n && !(mask[p[i] >> 3] & (1U << (p[i] & 7U)))) ++i;
    return i;
}

#endif
