#ifndef NEWOS_ARCH_AARCH64_TR_H
#define NEWOS_ARCH_AARCH64_TR_H

#include <arm_neon.h>

static inline size_t aarch64_translate_bytes(unsigned char *bytes, size_t n, const unsigned char *map) {
    uint8x16x4_t a = vld1q_u8_x4(map), b = vld1q_u8_x4(map + 64);
    uint8x16x4_t c = vld1q_u8_x4(map + 128), d = vld1q_u8_x4(map + 192);
    size_t i = 0;
    for (; n - i >= 16; i += 16) {
        uint8x16_t in = vld1q_u8(bytes + i);
        /* Each lookup replaces only lanes in its 64-byte quarter. */
        uint8x16_t out = vqtbl4q_u8(a, in);
        out = vqtbx4q_u8(out, b, vsubq_u8(in, vdupq_n_u8(64)));
        out = vqtbx4q_u8(out, c, vsubq_u8(in, vdupq_n_u8(128)));
        out = vqtbx4q_u8(out, d, vsubq_u8(in, vdupq_n_u8(192)));
        vst1q_u8(bytes + i, out);
    }
    return i;
}

#endif
