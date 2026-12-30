#ifndef NEWOS_PLATFORM_COMMON_GREP_H
#define NEWOS_PLATFORM_COMMON_GREP_H

#include "runtime.h"

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(NEWOS_GREP_DISABLE_NEON)
#include "../../arch/aarch64/grep.h"
#define NEWOS_GREP_NEON 1
#else
static inline int grep_zero_byte(unsigned long long v) {
    return ((v - 0x0101010101010101ULL) & ~v & 0x8080808080808080ULL) != 0;
}
#endif

/* Stop at either sentinel without reading beyond the supplied span. */
static inline size_t platform_grep_skip(const char *data, size_t n, unsigned char a, unsigned char b) {
    const unsigned char *p = (const unsigned char *)data;
#if defined(NEWOS_GREP_NEON)
    size_t i = aarch64_grep_skip(p, n, a, b);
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

#endif
