#ifndef NEWOS_X86_64_AVX2_H
#define NEWOS_X86_64_AVX2_H

#include <stddef.h>
#include <stdint.h>

typedef char X86Wide __attribute__((__vector_size__(32), __aligned__(1), __may_alias__));

#if !defined(NEWOS_MEMORY_DISABLE_SSE2)
/* Load the entire group before stores can overwrite any of its input. */
static __attribute__((target("avx2"))) size_t x86_move_backward(unsigned char *dst, const unsigned char *src, size_t n) {
    while ((uintptr_t)(dst + n) & 31U) {
        --n;
        dst[n] = src[n];
    }
    while (n >= 128U) {
        n -= 128U;
        const X86Wide *in = (const X86Wide *)(src + n);
        volatile X86Wide *out = (volatile X86Wide *)(dst + n);
        X86Wide a = in[0], b = in[1], c = in[2], d = in[3];
        out[3] = d;
        out[2] = c;
        out[1] = b;
        out[0] = a;
    }
    __builtin_ia32_vzeroupper();
    return n;
}
#endif

/* As with the SSE2 loads, string callers guarantee a readable page, not
   necessarily a C object extending beyond the first terminator. */
static inline __attribute__((target("avx2"))) X86Wide x86_wide_load(uintptr_t address) {
    X86Wide bytes;
    __asm__ volatile("vmovdqu %1, %0" : "=x"(bytes) : "m"(*(const char *)address) : "memory");
    return bytes;
}

static inline __attribute__((target("avx2"))) X86Wide x86_wide_min(X86Wide a, X86Wide b) {
    X86Wide result;
    __asm__("vpminub %2, %1, %0" : "=x"(result) : "x"(a), "x"(b));
    return result;
}

/* Skip only complete groups. The caller locates the first hit and handles the tail. */
static __attribute__((target("avx2"))) size_t x86_wide_skip(uintptr_t p, size_t n, unsigned char byte) {
    size_t i = 0;
    while (n - i >= 128U) {
        X86Wide a = x86_wide_load(p + i), b = x86_wide_load(p + i + 32);
        X86Wide c = x86_wide_load(p + i + 64), d = x86_wide_load(p + i + 96);
        X86Wide hits = (X86Wide)((a == (char)byte) | (b == (char)byte) |
                                 (c == (char)byte) | (d == (char)byte));
        if (__builtin_ia32_pmovmskb256(hits)) break;
        i += 128;
    }
    __builtin_ia32_vzeroupper();
    return i;
}

static __attribute__((target("avx2"))) size_t x86_wide_equal(uintptr_t a, uintptr_t b, size_t n, int strings) {
    size_t i = 0;
    while (n - i >= 128U) {
        X86Wide x = x86_wide_load(a + i), y = x86_wide_load(a + i + 32);
        X86Wide z = x86_wide_load(a + i + 64), w = x86_wide_load(a + i + 96);
        X86Wide equal = (X86Wide)((x == x86_wide_load(b + i)) & (y == x86_wide_load(b + i + 32)) &
                                  (z == x86_wide_load(b + i + 64)) & (w == x86_wide_load(b + i + 96)));
        if (strings) {
            X86Wide minimum = x86_wide_min(x86_wide_min(x, y), x86_wide_min(z, w));
            equal &= (X86Wide)(minimum != 0);
        }
        if (__builtin_ia32_pmovmskb256(equal) != -1) break;
        i += 128;
    }
    __builtin_ia32_vzeroupper();
    return i;
}

#endif
