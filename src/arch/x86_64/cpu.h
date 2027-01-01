#ifndef NEWOS_X86_64_CPU_H
#define NEWOS_X86_64_CPU_H

enum { X86_DETECTED = 1, X86_ERMS = 2, X86_AVX2 = 4 };

static __attribute__((noinline)) unsigned x86_detect_features(void) {
    unsigned a, b, c, d;
    unsigned flags = X86_DETECTED;
    __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
    if (a >= 7) {
        __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
        if (b & (1U << 9)) flags |= X86_ERMS;
#if !defined(NEWOS_DISABLE_AVX2)
        if (b & (1U << 5)) {
            /* OSXSAVE and AVX must be present, and the OS must save XMM and YMM. */
            __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
            if ((c & (3U << 27)) == (3U << 27)) {
                __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
                if ((a & 6U) == 6U) flags |= X86_AVX2;
            }
        }
#endif
    }
    return flags;
}

static inline unsigned x86_features(void) {
    static unsigned char cached;
    unsigned flags = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (!flags) {
        flags = x86_detect_features();
        __atomic_store_n(&cached, (unsigned char)flags, __ATOMIC_RELAXED);
    }
    return flags;
}

#endif
