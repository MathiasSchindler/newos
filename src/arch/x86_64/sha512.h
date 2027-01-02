#ifndef NEWOS_X86_64_SHA512_H
#define NEWOS_X86_64_SHA512_H

typedef unsigned long long Sha512Pair __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));

/* W[t] depends on W[t-2], so two adjacent schedule words are independent. */
static inline __attribute__((always_inline)) void x86_sha512_schedule(unsigned long long *w) {
    Sha512Pair y = *(const Sha512Pair *)(w + 14);
    for (unsigned int j = 0; j < 8; j += 2) {
        Sha512Pair x = *(const Sha512Pair *)(w + j + 1);
        Sha512Pair s0 = (x >> 1) ^ (x << 63) ^ (x >> 8) ^ (x << 56) ^ (x >> 7);
        Sha512Pair s1 = (y >> 19) ^ (y << 45) ^ (y >> 61) ^ (y << 3) ^ (y >> 6);
        y = *(const Sha512Pair *)(w + j) + *(const Sha512Pair *)(w + j + 9) + s0 + s1;
        *(Sha512Pair *)(w + j + 16) = y;
    }
}

#endif
