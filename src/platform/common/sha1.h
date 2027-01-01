#ifndef NEWOS_PLATFORM_SHA1_H
#define NEWOS_PLATFORM_SHA1_H

#include <stddef.h>

#if defined(__x86_64__) && defined(__SSE2__) && (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 12)) && \
    !defined(NEWOS_DISABLE_SHA_NI)
#include "../../arch/x86_64/cpu.h"
#include "../../arch/x86_64/sha1.h"
static inline int platform_sha1_blocks(unsigned int *state, const unsigned char *data, size_t blocks) {
    static unsigned char cached;
    if (!(x86_features_for(&cached, X86_SHA) & X86_SHA)) return 0;
    x86_sha1_blocks(state, data, blocks);
    return 1;
}
#define PLATFORM_SHA1_BLOCKS platform_sha1_blocks
#endif

#endif
