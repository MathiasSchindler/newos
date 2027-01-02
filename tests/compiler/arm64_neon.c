/* Compile each half independently so neither compiler can change the ABI. */
#include <arm_neon.h>

#ifdef CHECK_NEON
extern uint8x16_t combine(unsigned, uint8x16_t, unsigned char, uint8x16_t);
extern unsigned long check_call(const unsigned char *);
extern unsigned long bit_ops(unsigned, unsigned long);

uint8x16_t host_load(const unsigned char *p) {
    return vld1q_u8(p);
}

int main(void) {
    unsigned char bytes[16], actual[16];
    for (int i = 0; i < 16; ++i) bytes[i] = (unsigned char)(i * 13);
    uint8x16_t v = combine(7, vld1q_u8(bytes), 31, vdupq_n_u8(83));
    vst1q_u8(actual, v);
    for (int i = 0; i < 16; ++i)
        if (actual[i] != (unsigned char)((bytes[i] ^ 83) + 38)) return 1;
    for (int i = 0; i < 16; ++i) {
        unsigned char saved = bytes[i];
        bytes[i] = 255;
        if (check_call(bytes) != (unsigned)i) return 2;
        bytes[i] = saved;
    }
    if (check_call(bytes) != 16) return 3;
    for (unsigned i = 0; i < 64; ++i) {
        unsigned x = 1U << (i % 32);
        unsigned long y = 1UL << i;
        if (bit_ops(x, y) != (__builtin_bswap64(y) ^ (31 - i % 32) ^ i)) return 4;
    }
    return 0;
}
#else
#if !defined(__has_builtin) || !__has_builtin(__builtin_clz) || __has_builtin(__unknown_builtin)
#error invalid feature detection
#endif
extern uint8x16_t host_load(const unsigned char *);

uint8x16_t combine(unsigned bias, uint8x16_t x, unsigned char b, uint8x16_t mask) {
    return vaddq_u8(veorq_u8(x, mask), vdupq_n_u8(bias + b));
}

unsigned long check_call(const unsigned char *p) {
    uint8x16_t hits = vceqq_u8(vdupq_n_u8(255), host_load(p));
    uint8x8_t pairs = vshrn_n_u16(vreinterpretq_u16_u8(hits), 4);
    unsigned long long bits = vget_lane_u64(vreinterpret_u64_u8(pairs), 0);
    return bits ? __builtin_ctzll(bits) / 4 : 16;
}

unsigned long bit_ops(unsigned x, unsigned long y) {
    return __builtin_bswap64(y) ^ __builtin_clz(x) ^ __builtin_ctzll(y);
}
#endif
