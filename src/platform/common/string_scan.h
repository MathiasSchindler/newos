#ifndef NEWOS_PLATFORM_STRING_SCAN_H
#define NEWOS_PLATFORM_STRING_SCAN_H

#include <stddef.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(hwaddress_sanitizer) || __has_feature(memory_sanitizer)
#define NEWOS_CHECKED_STRINGS 1
#endif
#endif

#if defined(__aarch64__) && !defined(__AARCH64EB__) && (defined(__ARM_NEON) || defined(__NCC_NEON__)) && \
    !defined(__ARM_FEATURE_MEMORY_TAGGING) && !defined(__SANITIZE_ADDRESS__) && \
    !defined(NEWOS_CHECKED_STRINGS) && !defined(NEWOS_STRING_DISABLE_NEON)
#include "../../arch/aarch64/string_scan.h"
#define platform_string_span aarch64_string_span
#define platform_string_compare aarch64_string_compare
#elif defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(__SANITIZE_ADDRESS__) && !defined(NEWOS_CHECKED_STRINGS) && !defined(NEWOS_STRING_DISABLE_SSE2)
#include "../../arch/x86_64/scan.h"
#define platform_ascii_record_span x86_ascii_record_span
#define platform_string_span x86_string_span
#define platform_string_compare x86_string_compare
#else
static inline size_t platform_string_span(const char *s, size_t limit, unsigned char stop) {
    size_t i = 0;
    while (i < limit && s[i] && (unsigned char)s[i] != stop) ++i;
    return i;
}

static inline int platform_string_compare(const char *a, const char *b, size_t limit) {
    while (limit && *a && *a == *b) { ++a; ++b; --limit; }
    return limit ? (unsigned char)*a - (unsigned char)*b : 0;
}
#endif

#ifndef platform_ascii_record_span
static inline size_t platform_ascii_record_span(const char *s, size_t length, char delimiter) {
    size_t i = 0;
    while (i < length && (unsigned char)s[i] < 128U && s[i] != delimiter && s[i] != '\r') ++i;
    return i;
}
#endif

static inline size_t platform_string_length(const char *s, size_t limit) {
    return platform_string_span(s, limit, 0);
}

#endif
