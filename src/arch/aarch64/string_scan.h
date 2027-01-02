#ifndef NEWOS_AARCH64_STRING_SCAN_H
#define NEWOS_AARCH64_STRING_SCAN_H

#include "byte_scan.h"
#include <stdint.h>

/* NUL-terminated strings have no known allocation size. Issue a native
   load only within one 4 KiB subpage, and never past a supplied limit. */
#if defined(__NCC_NEON__)
#define aarch64_string_load(p) vld1q_u8(p)
#else
static inline uint8x16_t aarch64_string_load(const char *p) {
    uint8x16_t bytes;
    __asm__ volatile("ldr %q0, [%1]" : "=w"(bytes) : "r"(p) : "memory");
    return bytes;
}
#endif

static inline size_t aarch64_string_span(const char *p, size_t limit, unsigned char stop) {
    size_t i = 0;
    while (limit - i >= 16U) {
        if (((uintptr_t)(p + i) & 4095U) > 4080U) {
            if (!p[i] || (unsigned char)p[i] == stop) return i;
            ++i;
            continue;
        }
        uint8x16_t v = aarch64_string_load(p + i);
        size_t first = aarch64_first_hit(vorrq_u8(vceqzq_u8(v), vceqq_u8(v, vdupq_n_u8(stop))));
        if (first < 16) return i + first;
        i += 16;
    }
    while (i < limit && p[i] && (unsigned char)p[i] != stop) ++i;
    return i;
}

static inline int aarch64_string_compare(const char *a, const char *b, size_t limit) {
    while (limit >= 16U) {
        if (((uintptr_t)a & 4095U) > 4080U || ((uintptr_t)b & 4095U) > 4080U) {
            if (!*a || *a != *b) break;
            ++a;
            ++b;
            --limit;
            continue;
        }
        uint8x16_t x = aarch64_string_load(a), y = aarch64_string_load(b);
        size_t first = aarch64_first_hit(vorrq_u8(vceqzq_u8(x), vmvnq_u8(vceqq_u8(x, y))));
        if (first < 16) return (unsigned char)a[first] - (unsigned char)b[first];
        a += 16;
        b += 16;
        limit -= 16;
    }
    while (limit && *a && *a == *b) { ++a; ++b; --limit; }
    return limit ? (unsigned char)*a - (unsigned char)*b : 0;
}

#endif
