#ifndef NEWOS_PLATFORM_MEMORY_OPS_H
#define NEWOS_PLATFORM_MEMORY_OPS_H

#include "../../arch/features.h"

#if defined(NEWOS_HAVE_NEON_BYTES) && !defined(NEWOS_MEMORY_DISABLE_NEON)
#include "../../arch/aarch64/memory.h"
#define PLATFORM_COPY64 aarch64_copy64
#define PLATFORM_COPY32 aarch64_copy32
#define PLATFORM_COMPARE_BYTES aarch64_compare_bytes
#define PLATFORM_FIND_BYTE(p, n, byte) aarch64_skip_pair(p, n, byte, byte)
#elif defined(NEWOS_HAVE_SSE2)
#include "../../arch/x86_64/memory.h"
#if !defined(NEWOS_MEMORY_DISABLE_SSE2)
#define PLATFORM_COPY_FORWARD x86_copy_forward
#define PLATFORM_COMPARE_BYTES x86_compare_bytes
#define PLATFORM_FIND_BYTE x86_find_byte
#define PLATFORM_FILL x86_fill
#define PLATFORM_MOVE_BACKWARD_BULK x86_move_backward_bulk
#define PLATFORM_COPY_LANE X86Bytes
#endif
#endif

#ifndef PLATFORM_COPY_LANE
#define PLATFORM_COPY_LANE RtWord
#endif

#endif
