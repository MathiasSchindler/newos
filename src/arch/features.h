#ifndef NEWOS_ARCH_FEATURES_H
#define NEWOS_ARCH_FEATURES_H

#include "../platform/common/compiler_features.h"

#if defined(__aarch64__) && !defined(__AARCH64EB__)
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define NEWOS_HAVE_NEON 1
#endif
/* The byte kernels need only a subset of the full Arm intrinsic interface. */
#if defined(NEWOS_HAVE_NEON) || defined(__NCC_NEON__)
#define NEWOS_HAVE_NEON_BYTES 1
#endif
#elif defined(__x86_64__) && defined(__SSE2__) && defined(NEWOS_HAVE_GNU_VECTORS)
#define NEWOS_HAVE_SSE2 1
#endif

#endif
