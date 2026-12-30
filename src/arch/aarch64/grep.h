#ifndef NEWOS_ARCH_AARCH64_GREP_H
#define NEWOS_ARCH_AARCH64_GREP_H

#include <arm_neon.h>

static inline size_t aarch64_grep_skip(const unsigned char *p, size_t n, unsigned char a, unsigned char b) {
    size_t i = 0;
    while (n - i >= 16U) {
        uint8x16_t v = vld1q_u8(p + i);
        uint8x16_t hit = vorrq_u8(vceqq_u8(v, vdupq_n_u8(a)), vceqq_u8(v, vdupq_n_u8(b)));
        if (vmaxvq_u8(hit)) break;
        i += 16U;
    }
    return i;
}

#endif
