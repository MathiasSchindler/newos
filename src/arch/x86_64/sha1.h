#ifndef NEWOS_X86_64_SHA1_H
#define NEWOS_X86_64_SHA1_H

#include <stddef.h>

typedef unsigned int Sha1Words __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));
typedef int Sha1Ints __attribute__((__vector_size__(16)));

static inline __attribute__((target("sha,ssse3"), always_inline))
Sha1Words x86_sha1_load(const unsigned char *data) {
    const Sha1Words reverse = {0x0c0d0e0fU, 0x08090a0bU, 0x04050607U, 0x00010203U};
    Sha1Words words = *(const Sha1Words *)data;
    __asm__("pshufb %1, %0" : "+x"(words) : "x"(reverse));
    return words;
}

static __attribute__((target("sha,ssse3")))
void x86_sha1_blocks(unsigned int *state, const unsigned char *data, size_t blocks) {
    /* SHA1RNDS4 takes ABCD high lane first and E added to the first word. */
    Sha1Words abcd = {state[3], state[2], state[1], state[0]};
    Sha1Words e = {0, 0, 0, state[4]};
    while (blocks--) {
        Sha1Words saved = abcd, saved_e = e, previous;
        Sha1Words w0 = x86_sha1_load(data), w1 = x86_sha1_load(data + 16);
        Sha1Words w2 = x86_sha1_load(data + 32), w3 = x86_sha1_load(data + 48);
        e += w0;

#define SHA1_FOUR(phase) do { \
    previous = abcd; \
    abcd = (Sha1Words)__builtin_ia32_sha1rnds4((Sha1Ints)previous, (Sha1Ints)e, phase); \
    e = (Sha1Words)__builtin_ia32_sha1nexte((Sha1Ints)previous, (Sha1Ints)w1); \
    Sha1Ints next = __builtin_ia32_sha1msg1((Sha1Ints)w0, (Sha1Ints)w1) ^ (Sha1Ints)w2; \
    w0 = w1; w1 = w2; w2 = w3; \
    w3 = (Sha1Words)__builtin_ia32_sha1msg2(next, (Sha1Ints)w3); \
} while (0)
#define SHA1_TWENTY(phase) do { \
    SHA1_FOUR(phase); SHA1_FOUR(phase); SHA1_FOUR(phase); SHA1_FOUR(phase); SHA1_FOUR(phase); \
} while (0)
        SHA1_TWENTY(0);
        SHA1_TWENTY(1);
        SHA1_TWENTY(2);
        SHA1_TWENTY(3);
#undef SHA1_TWENTY
#undef SHA1_FOUR
        abcd += saved;
        e = (Sha1Words)__builtin_ia32_sha1nexte((Sha1Ints)previous, (Sha1Ints)saved_e);
        data += 64;
    }
    *(Sha1Words *)state = __builtin_shufflevector(abcd, abcd, 3, 2, 1, 0);
    state[4] = e[3];
}

#endif
