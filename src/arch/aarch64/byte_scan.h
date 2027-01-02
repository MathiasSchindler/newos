#ifndef NEWOS_AARCH64_BYTE_SCAN_H
#define NEWOS_AARCH64_BYTE_SCAN_H

#include <arm_neon.h>

/* Adjacent hit lanes become two nibbles in one byte on little endian. */
#if defined(__NCC_NEON__)
#define aarch64_first_hit __builtin_neon_first
#define aarch64_byte_hits(p, a, b) __builtin_neon_pair(vld1q_u8(p), vdupq_n_u8(a), vdupq_n_u8(b))
#else
static inline size_t aarch64_first_hit(uint8x16_t hit) {
    uint8x8_t pairs = vshrn_n_u16(vreinterpretq_u16_u8(hit), 4);
    unsigned long long bits = vget_lane_u64(vreinterpret_u64_u8(pairs), 0);
    return bits ? (size_t)__builtin_ctzll(bits) / 4U : 16U;
}

static inline uint8x16_t aarch64_byte_hits(const unsigned char *p, unsigned char a, unsigned char b) {
    uint8x16_t v = vld1q_u8(p);
    return vorrq_u8(vceqq_u8(v, vdupq_n_u8(a)), vceqq_u8(v, vdupq_n_u8(b)));
}
#endif

/* At least one complete vector is available. */
static inline size_t aarch64_skip_pair(const unsigned char *p, size_t n, unsigned char a, unsigned char b) {
    size_t i = aarch64_first_hit(aarch64_byte_hits(p, a, b));
    if (i != 16U) return i;
    while (n - i >= 64U) {
        uint8x16_t lo = vorrq_u8(aarch64_byte_hits(p + i, a, b), aarch64_byte_hits(p + i + 16, a, b));
        uint8x16_t hi = vorrq_u8(aarch64_byte_hits(p + i + 32, a, b), aarch64_byte_hits(p + i + 48, a, b));
        if (vmaxvq_u8(vorrq_u8(lo, hi))) break;
        i += 64U;
    }
    while (n - i >= 16U) {
        size_t first = aarch64_first_hit(aarch64_byte_hits(p + i, a, b));
        if (first != 16U) return i + first;
        i += 16U;
    }
    /* The overlap has already been checked; no load crosses the end. */
    if (i < n) return n - 16U + aarch64_first_hit(aarch64_byte_hits(p + n - 16U, a, b));
    return i;
}

#endif
