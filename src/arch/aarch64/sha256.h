#ifndef NEWOS_AARCH64_SHA256_H
#define NEWOS_AARCH64_SHA256_H

#include <arm_neon.h>
#include <stddef.h>

static inline int aarch64_sha256_blocks(unsigned int *state, const unsigned char *data,
                                       size_t blocks, const unsigned int *k) {
    uint32x4_t a = vld1q_u32(state), b = vld1q_u32(state + 4);
    while (blocks--) {
        uint32x4_t saved_a = a, saved_b = b;
        uint32x4_t w0 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data)));
        uint32x4_t w1 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + 16)));
        uint32x4_t w2 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + 32)));
        uint32x4_t w3 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + 48)));
        for (unsigned i = 0; i < 64; i += 4) {
            uint32x4_t wk = vaddq_u32(w0, vld1q_u32(k + i));
            uint32x4_t previous = a;
            a = vsha256hq_u32(a, b, wk);
            b = vsha256h2q_u32(b, previous, wk);
            uint32x4_t next = vsha256su1q_u32(vsha256su0q_u32(w0, w1), w2, w3);
            w0 = w1;
            w1 = w2;
            w2 = w3;
            w3 = next;
        }
        a = vaddq_u32(a, saved_a);
        b = vaddq_u32(b, saved_b);
        data += 64;
    }
    vst1q_u32(state, a);
    vst1q_u32(state + 4, b);
    return 1;
}

#endif
