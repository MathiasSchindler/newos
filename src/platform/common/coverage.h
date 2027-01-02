#ifndef NEWOS_PLATFORM_COVERAGE_H
#define NEWOS_PLATFORM_COVERAGE_H

#include "../../arch/features.h"
#include <stdint.h>

/* Convert complete vectors of 0..64 sample counts; the caller owns the tail. */
#if !defined(FR_RASTER_DISABLE_SIMD) && defined(NEWOS_HAVE_SSE2)
#include "../../arch/x86_64/coverage.h"
#define platform_coverage64 arch_coverage64
#elif !defined(FR_RASTER_DISABLE_SIMD) && defined(NEWOS_HAVE_NEON)
#include "../../arch/aarch64/coverage.h"
#define platform_coverage64 arch_coverage64
#else
static inline int platform_coverage64(uint8_t *row, const uint16_t *coverage, int width) {
    (void)row;
    (void)coverage;
    (void)width;
    return 0;
}
#endif

#endif
