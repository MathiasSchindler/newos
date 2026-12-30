#ifndef NEWOS_ARCH_AARCH64_BASE64_H
#define NEWOS_ARCH_AARCH64_BASE64_H

#include <arm_neon.h>
#include <stddef.h>

typedef uint8x16x4_t PlatformBase64EncodeTable;

typedef struct {
    uint8x16x4_t low, high;
} Aarch64Base64DecodeTable;

static inline void aarch64_base64_init_encode(PlatformBase64EncodeTable *table, const unsigned char alphabet[64]) {
    *table = vld1q_u8_x4(alphabet);
}

static inline void aarch64_base64_init_decode(Aarch64Base64DecodeTable *table, const unsigned char map[256]) {
    table->low = vld1q_u8_x4(map);
    table->high = vld1q_u8_x4(map + 64U);
}

static inline size_t platform_base64_encode_bulk(const unsigned char *input, unsigned char *out,
                                                size_t groups, const PlatformBase64EncodeTable *table) {
    size_t done = 0U;
    uint8x16x4_t alphabet = *table;
    uint8x16_t mask = vdupq_n_u8(63);
    while (groups - done >= 16U) {
        uint8x16x3_t t = vld3q_u8(input);
        uint8x16x4_t q;
        q.val[0] = vqtbl4q_u8(alphabet, vshrq_n_u8(t.val[0], 2));
        q.val[1] = vqtbl4q_u8(alphabet, vandq_u8(mask, vsliq_n_u8(vshrq_n_u8(t.val[1], 4), t.val[0], 4)));
        q.val[2] = vqtbl4q_u8(alphabet, vandq_u8(mask, vsliq_n_u8(vshrq_n_u8(t.val[2], 6), t.val[1], 2)));
        q.val[3] = vqtbl4q_u8(alphabet, vandq_u8(mask, t.val[2]));
        vst4q_u8(out, q);
        input += 48U;
        out += 64U;
        done += 16U;
    }
    return done;
}

static inline size_t platform_base64_decode_bulk(const unsigned char *input, unsigned char *out,
                                                size_t groups, const Aarch64Base64DecodeTable *table) {
    size_t done = 0U;
    while (groups - done >= 16U) {
        uint8x16x4_t q = vld4q_u8(input);
        uint8x16x3_t t;
        uint8x16_t combined = vdupq_n_u8(0);
#if defined(__clang__)
#pragma clang loop unroll(full)
#elif defined(__GNUC__)
#pragma GCC unroll 4
#endif
        for (unsigned int j = 0; j < 4U; ++j) {
            uint8x16_t x = q.val[j];
            uint8x16_t v = vqtbx4q_u8(vdupq_n_u8(255), table->low, x);
            q.val[j] = vqtbx4q_u8(v, table->high, vsubq_u8(x, vdupq_n_u8(64)));
            combined = vorrq_u8(combined, q.val[j]);
        }
        /* Leave the whole block for scalar validation on any non-alphabet byte. */
        if (vmaxvq_u8(combined) > 63U) break;
        t.val[0] = vsliq_n_u8(vshrq_n_u8(q.val[1], 4), q.val[0], 2);
        t.val[1] = vsliq_n_u8(vshrq_n_u8(q.val[2], 2), q.val[1], 4);
        t.val[2] = vsliq_n_u8(q.val[3], q.val[2], 6);
        vst3q_u8(out, t);
        input += 64U;
        out += 48U;
        done += 16U;
    }
    return done;
}

#endif
