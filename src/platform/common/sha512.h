#ifndef NEWOS_PLATFORM_SHA512_H
#define NEWOS_PLATFORM_SHA512_H

static inline unsigned long long platform_sha512_load(const unsigned char *bytes) {
#if (defined(__GNUC__) || defined(__clang__)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    unsigned long long value;
    __builtin_memcpy(&value, bytes, sizeof(value));
    return __builtin_bswap64(value);
#else
    return ((unsigned long long)bytes[0] << 56) | ((unsigned long long)bytes[1] << 48) |
           ((unsigned long long)bytes[2] << 40) | ((unsigned long long)bytes[3] << 32) |
           ((unsigned long long)bytes[4] << 24) | ((unsigned long long)bytes[5] << 16) |
           ((unsigned long long)bytes[6] << 8) | bytes[7];
#endif
}

#if defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(NEWOS_SHA512_DISABLE_SSE2)
#include "../../arch/x86_64/sha512.h"
#define PLATFORM_SHA512_SCHEDULE x86_sha512_schedule
#endif

#endif
