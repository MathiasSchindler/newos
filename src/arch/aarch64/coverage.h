#ifndef NEWOS_ARCH_AARCH64_COVERAGE_H
#define NEWOS_ARCH_AARCH64_COVERAGE_H

#include <arm_neon.h>
#include <stdint.h>

static inline int arch_coverage64(uint8_t *row, const uint16_t *coverage, int width) {
    const uint16x8_t scale = vdupq_n_u16(255u);
    const uint16x8_t rounding = vdupq_n_u16(32u);
    int x = 0;

    for (; x + 8 <= width; x += 8) {
        uint16x8_t counts = vld1q_u16(coverage + x);
        uint16x8_t pixels = vshrq_n_u16(vaddq_u16(vmulq_u16(counts, scale), rounding), 6);
        vst1_u8(row + x, vmovn_u16(pixels));
    }
    return x;
}

#endif
