#ifndef NEWOS_X86_64_SHA256_H
#define NEWOS_X86_64_SHA256_H

#include <stddef.h>
#include "cpu.h"

typedef unsigned int ShaWords __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));
typedef int ShaInts __attribute__((__vector_size__(16)));

static inline __attribute__((target("sha,ssse3"), always_inline))
ShaWords x86_sha256_schedule(ShaWords a, ShaWords b, ShaWords c, ShaWords d) {
    ShaWords next = (ShaWords)__builtin_ia32_sha256msg1((ShaInts)a, (ShaInts)b);
    next += __builtin_shufflevector(c, d, 1, 2, 3, 4);
    return (ShaWords)__builtin_ia32_sha256msg2((ShaInts)next, (ShaInts)d);
}

static __attribute__((target("sha,ssse3")))
void x86_sha256_blocks(unsigned int *state, const unsigned char *data, size_t blocks, const unsigned int *k) {
    /* SHA256RNDS2 keeps ABEF and CDGH in separate registers, high lane first. */
    ShaWords abef = {state[5], state[4], state[1], state[0]};
    ShaWords cdgh = {state[7], state[6], state[3], state[2]};
    const ShaWords swap = {0x00010203U, 0x04050607U, 0x08090a0bU, 0x0c0d0e0fU};
    while (blocks--) {
        ShaWords saved_abef = abef, saved_cdgh = cdgh;
        ShaWords w0 = *(const ShaWords *)data, w1 = *(const ShaWords *)(data + 16);
        ShaWords w2 = *(const ShaWords *)(data + 32), w3 = *(const ShaWords *)(data + 48);
        __asm__("pshufb %1, %0" : "+x"(w0) : "x"(swap));
        __asm__("pshufb %1, %0" : "+x"(w1) : "x"(swap));
        __asm__("pshufb %1, %0" : "+x"(w2) : "x"(swap));
        __asm__("pshufb %1, %0" : "+x"(w3) : "x"(swap));
        for (unsigned i = 0; i < 64; i += 4) {
            ShaWords wk = w0 + *(const ShaWords *)(k + i);
            cdgh = (ShaWords)__builtin_ia32_sha256rnds2((ShaInts)cdgh, (ShaInts)abef, (ShaInts)wk);
            wk = __builtin_shufflevector(wk, wk, 2, 3, 0, 1);
            abef = (ShaWords)__builtin_ia32_sha256rnds2((ShaInts)abef, (ShaInts)cdgh, (ShaInts)wk);
            ShaWords next = x86_sha256_schedule(w0, w1, w2, w3);
            w0 = w1;
            w1 = w2;
            w2 = w3;
            w3 = next;
        }
        abef += saved_abef;
        cdgh += saved_cdgh;
        data += 64;
    }
    *(ShaWords *)state = __builtin_shufflevector(abef, cdgh, 3, 2, 7, 6);
    *(ShaWords *)(state + 4) = __builtin_shufflevector(abef, cdgh, 1, 0, 5, 4);
}

#endif
