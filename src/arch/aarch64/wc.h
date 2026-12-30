#ifndef NEWOS_ARCH_AARCH64_WC_H
#define NEWOS_ARCH_AARCH64_WC_H

#include <arm_neon.h>

_Static_assert(PLATFORM_WC_BLOCK_SIZE / 8U <= 65535U, "wc block exceeds the 16-bit lane capacity");

static inline size_t aarch64_wc_newlines(const unsigned char *data, size_t length) {
    uint16x8_t counts = vdupq_n_u16(0);
    /* Each 64 KiB read contributes at most 8192 to a lane. */
    for (size_t i = 0; i < length; i += 16U) {
        uint8x16_t match = vceqq_u8(vld1q_u8(data + i), vdupq_n_u8('\n'));
        counts = vpadalq_u8(counts, vshrq_n_u8(match, 7));
    }
    return vaddlvq_u16(counts);
}

static inline size_t aarch64_wc_ascii(const unsigned char *data, size_t length,
                                      int words, int printable, WcTextCounts *counts) {
    uint8x16_t offset = vdupq_n_u8(printable ? ' ' : 0U);
    unsigned int limit = printable ? 0x7fU - ' ' : 0x80U;
    uint8x16_t ch = vld1q_u8(data);
    if (vmaxvq_u8(vsubq_u8(ch, offset)) >= limit) return 0U;

    uint8x16_t previous = vdupq_n_u8(counts->in_word ? 0 : 255);
    uint16x8_t starts = vdupq_n_u16(0);
    uint16x8_t lines = vdupq_n_u16(0);
    size_t i = 0U;
    do {
        uint8x16_t nl = vceqq_u8(ch, vdupq_n_u8('\n'));
        lines = vpadalq_u8(lines, vshrq_n_u8(nl, 7));
        if (words) {
            uint8x16_t space = vorrq_u8(vceqq_u8(ch, vdupq_n_u8(' ')),
                vcleq_u8(vsubq_u8(ch, vdupq_n_u8('\t')), vdupq_n_u8('\r' - '\t')));
            /* A word starts at a non-space preceded by space, including across loads. */
            uint8x16_t start = vbicq_u8(vextq_u8(previous, space, 15), space);
            starts = vpadalq_u8(starts, vshrq_n_u8(start, 7));
            previous = space;
        }
        i += 16U;
        if (length - i < 16U) break;
        ch = vld1q_u8(data + i);
    } while (vmaxvq_u8(vsubq_u8(ch, offset)) < limit);
    counts->lines += vaddlvq_u16(lines);
    if (words) {
        counts->words += vaddlvq_u16(starts);
        counts->in_word = vgetq_lane_u8(previous, 15) == 0;
    }
    return i;
}

#endif
