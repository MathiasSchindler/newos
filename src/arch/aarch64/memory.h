#ifndef NEWOS_AARCH64_MEMORY_H
#define NEWOS_AARCH64_MEMORY_H

#include "byte_scan.h"

/* Each tuple load completes before the store, including for leftward overlap. */
#define aarch64_copy64(dst, src) vst1q_u8_x4((unsigned char *)(dst), vld1q_u8_x4((const unsigned char *)(src)))
#define aarch64_copy32(dst, src) vst1q_u8_x2((unsigned char *)(dst), vld1q_u8_x2((const unsigned char *)(src)))

static inline int aarch64_compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    if (*a != *b) return (int)*a - (int)*b;
    size_t i = 0;
    while (n - i >= 64U) {
        uint8x16_t x = veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i));
        uint8x16_t y = veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16));
        uint8x16_t z = veorq_u8(vld1q_u8(a + i + 32), vld1q_u8(b + i + 32));
        uint8x16_t w = veorq_u8(vld1q_u8(a + i + 48), vld1q_u8(b + i + 48));
        if (vmaxvq_u8(vorrq_u8(vorrq_u8(x, y), vorrq_u8(z, w)))) break;
        i += 64U;
    }
    if (i == n) return 0;
    if (n - i < 16U) i = n - 16U;
    for (;;) {
        uint8x16_t equal = vceqq_u8(vld1q_u8(a + i), vld1q_u8(b + i));
        size_t first = aarch64_first_hit(vmvnq_u8(equal));
        if (first < 16U) return (int)a[i + first] - (int)b[i + first];
        if (n - i == 16U) return 0;
        i = n - i < 32U ? n - 16U : i + 16U;
    }
}

#endif
