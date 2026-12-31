#ifndef NEWOS_AARCH64_BYTE_SCAN_H
#define NEWOS_AARCH64_BYTE_SCAN_H

#include <arm_neon.h>

/* Adjacent hit lanes become two nibbles in one byte on little endian. */
static inline size_t aarch64_first_hit(uint8x16_t hit) {
    uint8x8_t pairs = vshrn_n_u16(vreinterpretq_u16_u8(hit), 4);
    unsigned long long bits = vget_lane_u64(vreinterpret_u64_u8(pairs), 0);
    return bits ? (size_t)__builtin_ctzll(bits) / 4U : 16U;
}

#endif
