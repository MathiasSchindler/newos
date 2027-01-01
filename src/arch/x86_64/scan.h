#ifndef NEWOS_X86_64_SCAN_H
#define NEWOS_X86_64_SCAN_H

#include <stddef.h>
#include <stdint.h>

typedef char X86Bytes __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));

static inline unsigned x86_mask(X86Bytes lanes) {
    return (unsigned)__builtin_ia32_pmovmskb128(lanes);
}

/* n is a multiple of 16. Each match contributes 255 to the sum of absolute differences from zero. */
static inline size_t x86_count_byte(const unsigned char *p, size_t n, unsigned char byte) {
    typedef long long Sums __attribute__((__vector_size__(16)));
    Sums sums = {0, 0};
    for (size_t i = 0; i < n; i += 16U) {
        X86Bytes v = *(const X86Bytes *)(p + i);
        sums += __builtin_ia32_psadbw128((X86Bytes)(v == (char)byte), (X86Bytes){0});
    }
    return (size_t)(sums[0] + sums[1]) / 255U;
}

/* n counts possible starts, so the second load also ends within the input. */
static inline size_t x86_literal_candidate(const char *p, size_t n, const char *needle, size_t last) {
    size_t i = 0;
    while (n - i >= 16U) {
        X86Bytes a = *(const X86Bytes *)(p + i);
        X86Bytes b = *(const X86Bytes *)(p + i + last);
        unsigned hits = x86_mask((X86Bytes)((a == needle[0]) & (b == needle[last])));
        if (hits) return i + __builtin_ctz(hits);
        i += 16U;
    }
    while (i < n && (p[i] != needle[0] || p[i + last] != needle[last])) ++i;
    return i;
}

static inline X86Bytes x86_min_bytes(X86Bytes x, X86Bytes y) {
    __asm__("pminub %1, %0" : "+x"(x) : "x"(y));
    return x;
}

/* NUL may precede the end of the load. Only issue it within a readable
   4 KiB page and never across an explicit bound. */
static inline X86Bytes x86_string_load(const char *p, size_t offset) {
    X86Bytes bytes;
    uintptr_t address = (uintptr_t)p + offset;
    __asm__ volatile("movdqu %1, %0" : "=x"(bytes) : "m"(*(const char *)address) : "memory");
    return bytes;
}

static inline size_t x86_string_span(const char *p, size_t limit, unsigned char stop) {
    size_t i = 0;
    while (i < limit) {
        if (limit - i < 16U || ((uintptr_t)(p + i) & 4095U) > 4080U) {
            if (!p[i] || (unsigned char)p[i] == stop) return i;
            ++i;
            continue;
        }
        X86Bytes v = x86_string_load(p, i);
        unsigned hits = x86_mask((X86Bytes)((v == 0) | (v == (char)stop)));
        if (hits) return i + __builtin_ctz(hits);
        i += 16U;
        while (!stop && limit - i >= 64U && ((uintptr_t)(p + i) & 4095U) <= 4032U) {
            X86Bytes lo = x86_min_bytes(x86_string_load(p, i), x86_string_load(p, i + 16));
            X86Bytes hi = x86_min_bytes(x86_string_load(p, i + 32), x86_string_load(p, i + 48));
            if (x86_mask((X86Bytes)(x86_min_bytes(lo, hi) == 0))) break;
            i += 64U;
        }
    }
    return i;
}

/* Each lane is zero on either a mismatch or a common terminator. */
static inline X86Bytes x86_common_bytes(const char *a, const char *b, size_t offset) {
    X86Bytes x = x86_string_load(a, offset), y = x86_string_load(b, offset);
    return x & (X86Bytes)(x == y);
}

static inline int x86_string_compare(const char *a, const char *b, size_t limit) {
    while (limit >= 16U) {
        if (((uintptr_t)a & 4095U) > 4080U || ((uintptr_t)b & 4095U) > 4080U) {
            if (!*a || *a != *b) return (unsigned char)*a - (unsigned char)*b;
            ++a;
            ++b;
            --limit;
            continue;
        }
        unsigned hits = x86_mask((X86Bytes)(x86_common_bytes(a, b, 0) == 0));
        if (hits) {
            unsigned i = __builtin_ctz(hits);
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
        a += 16;
        b += 16;
        limit -= 16;
        while (limit >= 64U && ((uintptr_t)a & 4095U) <= 4032U && ((uintptr_t)b & 4095U) <= 4032U) {
            X86Bytes lo = x86_min_bytes(x86_common_bytes(a, b, 0), x86_common_bytes(a, b, 16));
            X86Bytes hi = x86_min_bytes(x86_common_bytes(a, b, 32), x86_common_bytes(a, b, 48));
            if (x86_mask((X86Bytes)(x86_min_bytes(lo, hi) == 0))) break;
            a += 64;
            b += 64;
            limit -= 64;
        }
    }
    while (limit && *a && *a == *b) { ++a; ++b; --limit; }
    return limit ? (unsigned char)*a - (unsigned char)*b : 0;
}

/* At least 16 bytes are available. Overlap the last vector with bytes
   already checked rather than loading beyond either span. */
static inline size_t x86_find_byte(const unsigned char *p, size_t n, unsigned char byte) {
    size_t i = 0;
    for (;;) {
        X86Bytes v = *(const X86Bytes *)(p + i);
        unsigned hits = x86_mask((X86Bytes)(v == (char)byte));
        if (hits) return i + __builtin_ctz(hits);
        i += 16U;
        while (n - i >= 64U) {
            const X86Bytes *v = (const X86Bytes *)(p + i);
            X86Bytes lo = (X86Bytes)((v[0] == (char)byte) | (v[1] == (char)byte));
            X86Bytes hi = (X86Bytes)((v[2] == (char)byte) | (v[3] == (char)byte));
            if (x86_mask(lo | hi)) break;
            i += 64U;
        }
        if (i == n) return n;
        if (n - i < 16U) i = n - 16U;
    }
}

static inline int x86_compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    size_t i = 0;
    for (;;) {
        X86Bytes x = *(const X86Bytes *)(a + i), y = *(const X86Bytes *)(b + i);
        unsigned hits = x86_mask((X86Bytes)(x == y)) ^ 0xffffU;
        if (hits) {
            i += __builtin_ctz(hits);
            return (int)a[i] - (int)b[i];
        }
        i += 16U;
        while (n - i >= 64U) {
            const X86Bytes *u = (const X86Bytes *)(a + i), *v = (const X86Bytes *)(b + i);
            X86Bytes lo = (u[0] ^ v[0]) | (u[1] ^ v[1]);
            X86Bytes hi = (u[2] ^ v[2]) | (u[3] ^ v[3]);
            if (x86_mask((X86Bytes)((lo | hi) == 0)) != 0xffffU) break;
            i += 64U;
        }
        if (i == n) return 0;
        if (n - i < 16U) i = n - 16U;
    }
}

#endif
