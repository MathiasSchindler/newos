#ifndef NEWOS_PLATFORM_COMMON_TR_H
#define NEWOS_PLATFORM_COMMON_TR_H

#include <stddef.h>

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__NCC_NEON__)) && !defined(NEWOS_TR_DISABLE_NEON)
#include "../../arch/aarch64/tr.h"
#define NEWOS_TR_NEON 1
#endif

static inline void platform_translate_bytes(unsigned char *bytes, size_t n, const unsigned char *map) {
    size_t i = 0;
#if defined(NEWOS_TR_NEON)
    if (n >= 64) i = aarch64_translate_bytes(bytes, n, map);
#endif
    for (; i < n; ++i) bytes[i] = map[bytes[i]];
}

#endif
