#ifndef NEWOS_COMPILER_FEATURES_H
#define NEWOS_COMPILER_FEATURES_H

/* Probe operations, not compiler identity. Older GNU-compatible frontends
   predate the individual feature queries. */
#if defined(__has_attribute)
#if __has_attribute(noinline)
#define NEWOS_NOINLINE __attribute__((noinline))
#endif
#if __has_attribute(no_instrument_function)
#define NEWOS_NOINSTR __attribute__((no_instrument_function))
#endif
#if __has_attribute(aligned) && __has_attribute(may_alias)
#define NEWOS_HAVE_ALIAS_WORDS 1
#endif
#elif defined(__GNUC__)
#define NEWOS_NOINLINE __attribute__((noinline))
#define NEWOS_NOINSTR __attribute__((no_instrument_function))
#define NEWOS_HAVE_ALIAS_WORDS 1
#elif defined(__NCC_UNALIGNED_WORD__)
#define NEWOS_HAVE_ALIAS_WORDS 1
#endif

#ifndef NEWOS_NOINLINE
#define NEWOS_NOINLINE
#endif
#ifndef NEWOS_NOINSTR
#define NEWOS_NOINSTR
#endif
#if defined(NEWOS_HAVE_ALIAS_WORDS)
#define NEWOS_UNALIGNED_ALIAS __attribute__((__aligned__(1), __may_alias__))
#endif

#if defined(__has_builtin)
#if __has_builtin(__builtin_clz)
#define NEWOS_HAVE_CLZ 1
#endif
#if __has_builtin(__builtin_memcpy) && __has_builtin(__builtin_memset)
#define NEWOS_HAVE_MEMORY_BUILTINS 1
#endif
#if __has_builtin(__builtin_bswap64)
#define NEWOS_HAVE_BSWAP64 1
#endif
#elif defined(__GNUC__)
#define NEWOS_HAVE_CLZ 1
#define NEWOS_HAVE_MEMORY_BUILTINS 1
#define NEWOS_HAVE_BSWAP64 1
#endif

#if defined(__clang__) || defined(__GNUC__)
#define NEWOS_HAVE_GNU_VECTORS 1
#define NEWOS_EXTENSION_BEGIN _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wpedantic\"")
#define NEWOS_EXTENSION_END _Pragma("GCC diagnostic pop")
#else
#define NEWOS_EXTENSION_BEGIN
#define NEWOS_EXTENSION_END
#endif

#if defined(__clang__)
#define NEWOS_UNROLL_FOUR _Pragma("clang loop unroll(full)")
#define NEWOS_HAVE_EXTENDED_X86_TARGETS 1
#define NEWOS_SCALAR_ROUNDS
#elif defined(__GNUC__)
#define NEWOS_UNROLL_FOUR _Pragma("GCC unroll 4")
#if __GNUC__ >= 12
#define NEWOS_HAVE_EXTENDED_X86_TARGETS 1
/* Prevent SLP from moving scalar rotate chains into vector registers. */
#define NEWOS_SCALAR_ROUNDS __attribute__((optimize("O3","no-tree-slp-vectorize")))
#endif
#else
#define NEWOS_UNROLL_FOUR
#endif

#endif
