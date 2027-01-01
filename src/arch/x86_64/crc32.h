#ifndef NEWOS_X86_64_CRC32_H
#define NEWOS_X86_64_CRC32_H

#include <stddef.h>
#include "cpu.h"

typedef long long CrcBlock __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));

static inline __attribute__((target("pclmul"), always_inline))
CrcBlock x86_crc_fold(CrcBlock a, CrcBlock b, CrcBlock powers) {
    return b ^ __builtin_ia32_pclmulqdq128(a, powers, 0x00) ^
               __builtin_ia32_pclmulqdq128(a, powers, 0x11);
}

static __attribute__((target("pclmul")))
void x86_crc32_fold(unsigned crc, const unsigned char *data, size_t n, unsigned char *tail) {
    /* Reflected IEEE CRC-32 folding factors for 512 and 128 bits, respectively. */
    const CrcBlock four = {0x154442bd4LL, 0x1c6e41596LL};
    const CrcBlock one = {0x1751997d0LL, 0x0ccaa009eLL};
    const CrcBlock *p = (const CrcBlock *)data;
    CrcBlock a = p[0] ^ (CrcBlock){crc, 0}, b = p[1], c = p[2], d = p[3];
    for (size_t i = 4; i < n / 16; i += 4) {
        a = x86_crc_fold(a, p[i], four);
        b = x86_crc_fold(b, p[i + 1], four);
        c = x86_crc_fold(c, p[i + 2], four);
        d = x86_crc_fold(d, p[i + 3], four);
    }
    a = x86_crc_fold(a, b, one);
    a = x86_crc_fold(a, c, one);
    *(CrcBlock *)tail = x86_crc_fold(a, d, one);
}

#endif
