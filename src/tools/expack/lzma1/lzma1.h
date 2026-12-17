#ifndef NEWOS_EXPACK_LZMA1_H
#define NEWOS_EXPACK_LZMA1_H

#include <stddef.h>

/* Raw LZMA1, lc=3 lp=0, end marker, no container or properties bytes.
   The ELF runner and packer use pb=0; the study can vary it. */
#ifndef EXPACK_LZMA_PB
#define EXPACK_LZMA_PB 0
#endif
#if EXPACK_LZMA_PB < 0 || EXPACK_LZMA_PB > 2
#error "The study supports pb=0, 1 or 2"
#endif
#define LZMA1_DICTIONARY (1U << 20)
#define LZMA1_END 0xffffffffU

enum {
    LZMA1_POSITIONS = 1U << EXPACK_LZMA_PB,
    LZMA1_POS_MASK = LZMA1_POSITIONS - 1U,
    LZMA1_LENGTH_MID = 2U + 8U * LZMA1_POSITIONS,
    LZMA1_LENGTH_HIGH = 2U + 16U * LZMA1_POSITIONS,
    LZMA1_LENGTH_PROBS = LZMA1_LENGTH_HIGH + 256U,
    LZMA1_REP = 12U * LZMA1_POSITIONS,
    LZMA1_SHORT_REP = LZMA1_REP + 48U,
    LZMA1_LENGTH = LZMA1_SHORT_REP + 12U * LZMA1_POSITIONS,
    LZMA1_DISTANCE = LZMA1_LENGTH + 2U * LZMA1_LENGTH_PROBS,
    LZMA1_LITERAL = LZMA1_DISTANCE + 400U,
    LZMA1_PROBS = LZMA1_LITERAL + 8U * 768U
};

typedef unsigned short Prob;

static inline size_t expack_lzma1_capacity(size_t size) {
    if (size > 0xffffffffU || size > ((size_t)-1 - 128U) / 2U) return 0U;
    return 2U * size + 128U;
}

/* Source and destination must not overlap. Both functions return zero on success.
   The encoder accepts up to 0xffffffff bytes and clears *written on failure.
   The decoder requires the exact output size, not just an upper bound. */
int expack_lzma1_encode(const unsigned char *src, size_t size, unsigned char *dst,
                        size_t capacity, size_t *written);
int expack_lzma1_decode(const unsigned char *src, size_t size, unsigned char *dst, size_t capacity);

#endif
