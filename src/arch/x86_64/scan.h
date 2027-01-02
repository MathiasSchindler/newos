#ifndef NEWOS_X86_64_SCAN_H
#define NEWOS_X86_64_SCAN_H

#include <stddef.h>
#include <stdint.h>

#if !defined(NEWOS_DISABLE_AVX2)
/* The memory runtime owns the feature cache and wide loops for all callers. */
size_t x86_skip_long(uintptr_t p, size_t n, unsigned char byte);
size_t x86_compare_long(uintptr_t a, uintptr_t b, size_t n, int strings);
#endif

typedef char X86Bytes __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));

static inline unsigned x86_mask(X86Bytes lanes) {
    return (unsigned)__builtin_ia32_pmovmskb128(lanes);
}

static inline size_t x86_lower_ascii(char *p, size_t length) {
    size_t i = 0;
    for (; length - i >= 16; i += 16) {
        X86Bytes v = *(const X86Bytes *)(p + i);
        X86Bytes upper = (X86Bytes)((v >= 'A') & (v <= 'Z'));
        *(X86Bytes *)(p + i) = v | (upper & 0x20);
    }
    return i;
}

/* A set sign bit already marks a non-ASCII byte. CR may start a CRLF cluster. */
static inline size_t x86_ascii_record_span(const char *p, size_t n, char delimiter) {
    size_t i = 0;
    while (n - i >= 16U) {
        X86Bytes v = *(const X86Bytes *)(p + i);
        unsigned hits = x86_mask(v | (X86Bytes)(v == delimiter) | (X86Bytes)(v == '\r'));
        if (hits) return i + __builtin_ctz(hits);
        i += 16U;
    }
    while (i < n && (unsigned char)p[i] < 128U && p[i] != delimiter && p[i] != '\r') ++i;
    return i;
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
    X86Bytes first_byte = (X86Bytes){0} + needle[0];
    X86Bytes last_byte = (X86Bytes){0} + needle[last];
    while (n - i >= 16U) {
        X86Bytes a = *(const X86Bytes *)(p + i);
        X86Bytes b = *(const X86Bytes *)(p + i + last);
        unsigned hits = x86_mask((X86Bytes)((a == first_byte) & (b == last_byte)));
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
        /* Aligned groups cannot cross a 4 KiB page, even after many iterations. */
        i += 16U - ((uintptr_t)(p + i) & 15U);
        if (stop || ((uintptr_t)(p + i) & 63U)) continue;
        while (limit - i >= 64U) {
            X86Bytes lo = x86_min_bytes(x86_string_load(p, i), x86_string_load(p, i + 16));
            X86Bytes hi = x86_min_bytes(x86_string_load(p, i + 32), x86_string_load(p, i + 48));
            if (x86_mask((X86Bytes)(x86_min_bytes(lo, hi) == 0))) break;
            i += 64U;
#if !defined(NEWOS_DISABLE_AVX2)
            /* Only consider switching widths at the first aligned 128-byte group. */
            if (i <= 192U && !((uintptr_t)(p + i) & 127U) && limit - i >= 256U)
                i += x86_skip_long((uintptr_t)p + i, limit - i, 0);
#endif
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
        size_t room = 4096U - ((uintptr_t)a & 4095U);
        size_t other = 4096U - ((uintptr_t)b & 4095U);
        if (other < room) room = other;
        if (room < 16U) {
            if (!*a || *a != *b) return (unsigned char)*a - (unsigned char)*b;
            ++a;
            ++b;
            --limit;
            continue;
        }
        if (limit < room) room = limit;
        size_t i = 0;
        while (room - i >= 16U) {
            unsigned hits = x86_mask((X86Bytes)(x86_common_bytes(a, b, i) == 0));
            if (hits) {
                i += __builtin_ctz(hits);
                return (unsigned char)a[i] - (unsigned char)b[i];
            }
            i += 16U;
            if (i != 16U || room - i < 64U) continue;
            i -= (uintptr_t)(a + i) & 15U;
            while (room - i >= 64U) {
                X86Bytes lo = x86_min_bytes(x86_common_bytes(a, b, i), x86_common_bytes(a, b, i + 16));
                X86Bytes hi = x86_min_bytes(x86_common_bytes(a, b, i + 32), x86_common_bytes(a, b, i + 48));
                if (x86_mask((X86Bytes)(x86_min_bytes(lo, hi) == 0))) break;
                i += 64U;
#if !defined(NEWOS_DISABLE_AVX2)
                if (i <= 80U && room - i >= 256U)
                    i += x86_compare_long((uintptr_t)a + i, (uintptr_t)b + i, room - i, 1);
#endif
            }
        }
        /* Finish a bounded comparison in the same readable page. Overlap
           the checked bytes instead of falling back to a scalar tail. */
        if (room == limit && i < room) {
            i = room - 16U;
            unsigned hits = x86_mask((X86Bytes)(x86_common_bytes(a, b, i) == 0));
            if (!hits) return 0;
            i += __builtin_ctz(hits);
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
        a += i;
        b += i;
        limit -= i;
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
        if (i == 16U) {
            while (n - i >= 64U) {
                const X86Bytes *group = (const X86Bytes *)(p + i);
                X86Bytes lo = (X86Bytes)((group[0] == (char)byte) | (group[1] == (char)byte));
                X86Bytes hi = (X86Bytes)((group[2] == (char)byte) | (group[3] == (char)byte));
                if (x86_mask(lo | hi)) break;
                i += 64U;
#if !defined(NEWOS_DISABLE_AVX2)
                /* Don't pay for dispatch on short records in a large buffer. */
                if (i == 80U && n - i >= 256U)
                    i += x86_skip_long((uintptr_t)p + i, n - i, byte);
#endif
            }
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
        if (i == 16U) {
            while (n - i >= 64U) {
                const X86Bytes *u = (const X86Bytes *)(a + i), *v = (const X86Bytes *)(b + i);
                X86Bytes lo = (u[0] ^ v[0]) | (u[1] ^ v[1]);
                X86Bytes hi = (u[2] ^ v[2]) | (u[3] ^ v[3]);
                if (x86_mask((X86Bytes)((lo | hi) == 0)) != 0xffffU) break;
                i += 64U;
#if !defined(NEWOS_DISABLE_AVX2)
                if (i == 80U && n - i >= 256U) {
                    /* Reuse the checked 16 bytes to preserve base alignment. */
                    i = 64U + x86_compare_long((uintptr_t)a + 64U, (uintptr_t)b + 64U, n - 64U, 0);
                }
#endif
            }
        }
        if (i == n) return 0;
        if (n - i < 16U) i = n - 16U;
    }
}

#endif
