#ifndef NEWOS_ARCH_AARCH64_GREP_H
#define NEWOS_ARCH_AARCH64_GREP_H

#include "byte_scan.h"

/* n counts possible starts, not bytes: the second load is also in bounds. */
static inline size_t aarch64_grep_candidate(const unsigned char *p, size_t n,
                                             const unsigned char *needle, size_t last) {
    uint8x16_t a = vdupq_n_u8(needle[0]), b = vdupq_n_u8(needle[last]);
    size_t i = 0;
    while (n - i >= 16U) {
        uint8x16_t x = vceqq_u8(vld1q_u8(p + i), a);
        uint8x16_t y = vceqq_u8(vld1q_u8(p + i + last), b);
        size_t first = aarch64_first_hit(vandq_u8(x, y));
        if (first != 16U) return i + first;
        i += 16U;
    }
    while (i < n && (p[i] != needle[0] || p[i + last] != needle[last])) ++i;
    return i;
}

static inline size_t aarch64_lower_ascii(unsigned char *p, size_t n) {
    size_t i = 0;
    while (n - i >= 16U) {
        uint8x16_t x = vld1q_u8(p + i);
        uint8x16_t upper = vcleq_u8(vsubq_u8(x, vdupq_n_u8('A')), vdupq_n_u8('Z' - 'A'));
        vst1q_u8(p + i, vorrq_u8(x, vandq_u8(upper, vdupq_n_u8(32))));
        i += 16U;
    }
    return i;
}

static inline size_t aarch64_grep_set(const unsigned char *p, size_t n, const unsigned char *mask) {
    uint8x16x2_t table = vld1q_u8_x2(mask);
    size_t i = 0;
    while (n - i >= 16U) {
        uint8x16_t v = vld1q_u8(p + i);
        uint8x16_t bits = vqtbl2q_u8(table, vshrq_n_u8(v, 3));
        uint8x16_t selected = vshlq_u8(vdupq_n_u8(1), vreinterpretq_s8_u8(vandq_u8(v, vdupq_n_u8(7))));
        size_t first = aarch64_first_hit(vtstq_u8(bits, selected));
        if (first != 16U) return i + first;
        i += 16U;
    }
    return i;
}

#endif
