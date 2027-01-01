#ifndef NEWOS_PLATFORM_SHA256_H
#define NEWOS_PLATFORM_SHA256_H

#include <stddef.h>

#if defined(__aarch64__) && defined(NEWOS_CRYPTO_SHA256_ENABLE_ARM_SHA) && !defined(NEWOS_CRYPTO_SHA256_DISABLE_ARM_SHA)
#include "../../arch/aarch64/sha256.h"
#define PLATFORM_SHA256_BLOCKS aarch64_sha256_blocks
#elif defined(__x86_64__) && defined(__SSE2__) && (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 12)) && \
    !defined(NEWOS_DISABLE_SHA_NI) && !(defined(NEWOS_CRYPTO_SHA256_AVOID_STATIC_TABLES) && NEWOS_CRYPTO_SHA256_AVOID_STATIC_TABLES)
#include "../../arch/x86_64/sha256.h"
static inline int platform_sha256_blocks(unsigned int *state, const unsigned char *data,
                                         size_t blocks, const unsigned int *k) {
    static unsigned char cached;
    if (!(x86_features_for(&cached, X86_SHA) & X86_SHA)) return 0;
    x86_sha256_blocks(state, data, blocks, k);
    return 1;
}
#define PLATFORM_SHA256_BLOCKS platform_sha256_blocks
#endif

#endif
