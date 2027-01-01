#ifndef NEWOS_PLATFORM_CRC32_H
#define NEWOS_PLATFORM_CRC32_H

#include <stddef.h>

#if defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(NEWOS_DISABLE_PCLMUL)
#include "../../arch/x86_64/crc32.h"
#define PLATFORM_CRC32_FOLD x86_crc32_fold
#endif

static inline size_t platform_crc32_fold(unsigned crc, const unsigned char *data, size_t length,
                                         unsigned char tail[16]) {
#if defined(PLATFORM_CRC32_FOLD)
    static unsigned char cached;
    if (length >= 256U && (x86_features_for(&cached, X86_PCLMUL) & X86_PCLMUL)) {
        size_t n = length - length % 64U;
        PLATFORM_CRC32_FOLD(crc, data, n, tail);
        return n;
    }
#else
    (void)crc;
    (void)data;
    (void)length;
    (void)tail;
#endif
    return 0;
}

#endif
