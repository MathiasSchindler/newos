#ifndef NEWOS_PLATFORM_SHA1_H
#define NEWOS_PLATFORM_SHA1_H

#include <stddef.h>
#include "../../arch/features.h"

#if defined(NEWOS_HAVE_SSE2) && defined(NEWOS_HAVE_EXTENDED_X86_TARGETS) && !defined(NEWOS_DISABLE_SHA_NI)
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
