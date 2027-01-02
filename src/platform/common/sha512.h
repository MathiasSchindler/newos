#ifndef NEWOS_PLATFORM_SHA512_H
#define NEWOS_PLATFORM_SHA512_H

static inline unsigned long long platform_sha512_load(const unsigned char *bytes) {
#if (defined(__GNUC__) || defined(__clang__)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    unsigned long long value;
    __builtin_memcpy(&value, bytes, sizeof(value));
    return __builtin_bswap64(value);
#else
    return ((unsigned long long)bytes[0] << 56) | ((unsigned long long)bytes[1] << 48) |
           ((unsigned long long)bytes[2] << 40) | ((unsigned long long)bytes[3] << 32) |
           ((unsigned long long)bytes[4] << 24) | ((unsigned long long)bytes[5] << 16) |
           ((unsigned long long)bytes[6] << 8) | bytes[7];
#endif
}

#if defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(NEWOS_SHA512_DISABLE_SSE2)
#include "../../arch/x86_64/sha512.h"
#define PLATFORM_SHA512_SCHEDULE x86_sha512_schedule
#if !defined(NEWOS_DISABLE_AVX2) && !defined(NEWOS_SHA512_DISABLE_AVX512) && \
    (defined(__clang__) || __GNUC__ >= 12)
#include "../../arch/x86_64/cpu.h"
#define PLATFORM_SHA512_INLINE inline __attribute__((always_inline))
#ifdef __clang__
#define PLATFORM_SHA512_FAST __attribute__((target("avx512f,avx512vl,bmi2")))
#else
/* At -Oz GCC moves the scalar round state into vectors instead of using RORX. */
#define PLATFORM_SHA512_FAST __attribute__((target("avx512f,avx512vl,bmi2"), optimize("O3","no-tree-slp-vectorize")))
#endif
static inline int platform_sha512_fast(void) {
    static unsigned char cached;
    return (x86_features_for(&cached, X86_AVX512VL_BMI2) & X86_AVX512VL_BMI2) != 0;
}
#endif
#endif

#ifndef PLATFORM_SHA512_INLINE
#define PLATFORM_SHA512_INLINE
#endif

#endif
