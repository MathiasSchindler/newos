#ifndef NEWOS_PLATFORM_COMMON_TR_H
#define NEWOS_PLATFORM_COMMON_TR_H

#include <stddef.h>
#include "../../arch/features.h"

#if defined(NEWOS_HAVE_NEON_BYTES) && !defined(NEWOS_TR_DISABLE_NEON)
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
