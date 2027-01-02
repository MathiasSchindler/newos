#ifndef NEWOS_ARCH_X86_64_COVERAGE_H
#define NEWOS_ARCH_X86_64_COVERAGE_H

#include <emmintrin.h>
#include <stdint.h>

static inline int arch_coverage64(uint8_t *row, const uint16_t *coverage, int width) {
    const __m128i scale = _mm_set1_epi16(255);
    const __m128i rounding = _mm_set1_epi16(32);
    int x = 0;

    for (; x + 8 <= width; x += 8) {
        __m128i counts = _mm_loadu_si128((const __m128i *)(coverage + x));
        __m128i pixels = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(counts, scale), rounding), 6);
        pixels = _mm_packus_epi16(pixels, pixels);
        _mm_storel_epi64((__m128i *)(row + x), pixels);
    }
    return x;
}

#endif
