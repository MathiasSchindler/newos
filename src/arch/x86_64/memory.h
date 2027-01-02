#ifndef NEWOS_X86_64_MEMORY_H
#define NEWOS_X86_64_MEMORY_H

#include "cpu.h"
#include "scan.h"
#if !defined(NEWOS_DISABLE_AVX2)
#include "avx2.h"

size_t x86_skip_long(uintptr_t p, size_t n, unsigned char byte) {
    return (x86_features() & X86_AVX2) ? x86_wide_skip(p, n, byte) : 0;
}

size_t x86_compare_long(uintptr_t a, uintptr_t b, size_t n, int strings) {
    return (x86_features() & X86_AVX2) ? x86_wide_equal(a, b, n, strings) : 0;
}
#endif

#if !defined(NEWOS_MEMORY_DISABLE_SSE2)
static inline size_t x86_move_backward_bulk(unsigned char *dst, const unsigned char *src, size_t n) {
#if !defined(NEWOS_DISABLE_AVX2)
    if (x86_features() & X86_AVX2) return x86_move_backward(dst, src, n);
#endif
    while ((uintptr_t)(dst + n) & 15U) {
        --n;
        dst[n] = src[n];
    }
    return n;
}
#endif

static inline __attribute__((always_inline)) int x86_large_rep(size_t n) {
#if !defined(NEWOS_MEMORY_DISABLE_ERMS)
    /* Large streaming ranges can be slower with REP than with cached vector stores. */
    return n >= 1024U && n <= 1048576U && (x86_features() & X86_ERMS);
#else
    (void)n;
    return 0;
#endif
}

static inline void x86_fill(unsigned char *dst, unsigned char byte, size_t n) {
    if (n < 128U || x86_large_rep(n)) {
        __asm__ volatile("rep stosb" : "+D"(dst), "+c"(n) : "a"(byte) : "memory");
        return;
    }
    X86Bytes v = (X86Bytes){0} + (char)byte;
    unsigned char *end = dst + n;
    while (n >= 64U) {
        volatile X86Bytes *out = (volatile X86Bytes *)dst;
        out[0] = v;
        out[1] = v;
        out[2] = v;
        out[3] = v;
        dst += 64;
        n -= 64;
    }
    while (n >= 16U) {
        *(volatile X86Bytes *)dst = v;
        dst += 16;
        n -= 16;
    }
    if (n) *(volatile X86Bytes *)(end - 16) = v;
}

static inline void *x86_copy_forward(void *buffer, const unsigned char *src, size_t n) {
    unsigned char *dst = buffer;
    if (n < 16U) {
        typedef uint64_t Word __attribute__((__aligned__(1), __may_alias__));
        if (n >= 8U) {
            Word first = *(const Word *)src, last = *(const Word *)(src + n - 8);
            *(Word *)dst = first;
            *(Word *)(dst + n - 8) = last;
        } else {
            for (size_t i = 0; i < n; ++i) ((volatile unsigned char *)dst)[i] = src[i];
        }
        return buffer;
    }
    /* Near-forward 4 KiB aliases can serialize REP MOVSB even for disjoint buffers. */
    size_t distance = ((uintptr_t)dst - (uintptr_t)src) & 4095U;
    if (x86_large_rep(n) && (!distance || distance >= 64U)) {
        __asm__ volatile("rep movsb" : "+D"(dst), "+S"(src), "+c"(n) :: "memory");
        return buffer;
    }
    /* Save the overlapping tail before a leftward memmove can overwrite it. */
    unsigned char *end = dst + n;
    X86Bytes tail = *(const X86Bytes *)(src + n - 16);
    if (n >= 1024U) {
        while ((uintptr_t)dst & 15U) {
            *(volatile unsigned char *)dst++ = *src++;
            --n;
        }
    }
    while (n >= 64U) {
        const X86Bytes *in = (const X86Bytes *)src;
        volatile X86Bytes *out = (volatile X86Bytes *)dst;
        X86Bytes a = in[0], b = in[1], c = in[2], d = in[3];
        out[0] = a;
        out[1] = b;
        out[2] = c;
        out[3] = d;
        src += 64;
        dst += 64;
        n -= 64;
    }
    while (n >= 16U) {
        *(volatile X86Bytes *)dst = *(const X86Bytes *)src;
        dst += 16;
        src += 16;
        n -= 16;
    }
    if (n) *(volatile X86Bytes *)(end - 16) = tail;
    return buffer;
}

#endif
