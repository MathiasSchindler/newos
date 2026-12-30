#ifndef NEWOS_ARCH_AARCH64_GREP_H
#define NEWOS_ARCH_AARCH64_GREP_H

#include <arm_neon.h>

/* Adjacent hit lanes become two nibbles in one byte. */
static inline size_t aarch64_first_hit(uint8x16_t hit) {
    uint8x8_t pairs = vshrn_n_u16(vreinterpretq_u16_u8(hit), 4);
    unsigned long long bits = vget_lane_u64(vreinterpret_u64_u8(pairs), 0);
    return bits ? (size_t)__builtin_ctzll(bits) / 4U : 16U;
}

static inline size_t aarch64_grep_skip(const unsigned char *p, size_t n, unsigned char a, unsigned char b) {
    size_t i = 0;
    while (n - i >= 16U) {
        uint8x16_t v = vld1q_u8(p + i);
        uint8x16_t hit = vorrq_u8(vceqq_u8(v, vdupq_n_u8(a)), vceqq_u8(v, vdupq_n_u8(b)));
        size_t first = aarch64_first_hit(hit);
        if (first != 16U) return i + first;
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
