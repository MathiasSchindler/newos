#ifndef NEWOS_X86_64_CPU_H
#define NEWOS_X86_64_CPU_H

enum { X86_DETECTED = 1, X86_ERMS = 2, X86_AVX2 = 4, X86_SHA = 8, X86_PCLMUL = 16,
       X86_AVX512VL_BMI2 = 32 };

/* Each caller keeps one cache for a fixed mask. Unneeded probes compile out. */
static inline __attribute__((always_inline)) unsigned x86_features_for(unsigned char *cache, unsigned mask) {
    unsigned flags = __atomic_load_n(cache, __ATOMIC_RELAXED);
    if (flags) return flags;

    unsigned a, b, c, d;
    flags = X86_DETECTED;
    __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    unsigned features = c;
    if ((mask & X86_PCLMUL) && (features & (1U << 1))) flags |= X86_PCLMUL;
    __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
    if ((mask & (X86_ERMS | X86_SHA | X86_AVX2 | X86_AVX512VL_BMI2)) && a >= 7) {
        __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
        if ((mask & X86_ERMS) && (b & (1U << 9))) flags |= X86_ERMS;
        if ((mask & X86_SHA) && (b & (1U << 29)) && (features & (1U << 9))) flags |= X86_SHA;
#if !defined(NEWOS_DISABLE_AVX2)
        /* OSXSAVE and AVX must be present, and the OS must save XMM and YMM. */
        if ((mask & (X86_AVX2 | X86_AVX512VL_BMI2)) && (b & (1U << 5)) && (features & (3U << 27)) == (3U << 27)) {
            __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
            if ((a & 6U) == 6U) flags |= X86_AVX2;
            /* AVX-512 also needs OS support for opmask and the full ZMM state. */
            unsigned required = (1U << 16) | (1U << 31) | (1U << 8);
            if ((mask & X86_AVX512VL_BMI2) && (b & required) == required && (a & 0xe6U) == 0xe6U)
                flags |= X86_AVX512VL_BMI2;
        }
#endif
    }
    __atomic_store_n(cache, (unsigned char)flags, __ATOMIC_RELAXED);
    return flags;
}

static inline unsigned x86_features(void) {
    static unsigned char cached;
    return x86_features_for(&cached, X86_ERMS | X86_AVX2);
}

#endif
