/* Compile the kernels with ncc, and the independent checks with the host C compiler. */
#ifndef CHECK_KERNELS
unsigned sum(const unsigned *p, unsigned n) {
    unsigned result = 17;
    for (unsigned i = 0; i < n; ++i) result += p[i];
    return result;
}

unsigned above(const unsigned *p, unsigned n) {
    unsigned result = 0;
    for (unsigned i = 0; i < n; ++i) if (p[i] > 1000U) ++result;
    return result;
}

unsigned hits(const unsigned char *p, unsigned long n) {
    unsigned result = 0;
    for (unsigned long i = 0; i < n; ++i) result += p[i] == 10;
    return result;
}

unsigned difference(const unsigned *p, unsigned n) {
    unsigned result = 0;
    for (unsigned i = 1; i < n; ++i) result += p[i] ^ p[i-1];
    return result;
}

unsigned residues(const unsigned *p, unsigned n) {
    unsigned result = 0;
    for (unsigned i = 0; i < n; ++i) result += p[i] % 10U;
    return result;
}

void offset(const unsigned *p, unsigned n, unsigned *out) {
    for (unsigned i = 0; i < n; ++i) out[i] = p[i] + 17U;
}

unsigned search(const unsigned char *p, unsigned n) {
    for (unsigned i = 0; i < n; ++i) if (p[i] == 255U && p[i/2] == 254U) return i;
    return n;
}

unsigned accumulators(const unsigned *p, unsigned n) {
    unsigned a=0, b=0, c=0, d=0;
    for (unsigned i=0; i<n; i+=4) {
        a += p[i];
        b += p[i+1];
        c += p[i+2];
        d += p[i+3];
    }
    return a + b + c + d;
}

unsigned reuse(unsigned x, unsigned y) {
    unsigned a = x + y;
    unsigned b = a * 7U + x;
    unsigned c = b ^ y;
    unsigned d = c + a;
    unsigned e = d * 13U + c;
    unsigned f = e + y;
    unsigned g = f * 3U + e;
    unsigned h = g ^ (x >> 5);
    return h + y;
}

void arithmetic(unsigned x, unsigned long y, int a, long b, unsigned long *out) {
    out[0] = x / 7U;
    out[1] = x % 10U;
    out[2] = y / 7UL;
    out[3] = y % 31UL;
    out[4] = a / 3;
    out[5] = a % 8;
    out[6] = b / 7L;
    out[7] = b % 10L;
    out[8] = (x * (x + 3U) + (x ^ 2U) * (x + 4U)) >> 2;
    out[9] = (x & 1U) + (y % 256UL);
}
#else
#include <limits.h>
#include <string.h>

extern unsigned sum(const unsigned *, unsigned);
extern unsigned above(const unsigned *, unsigned);
extern unsigned hits(const unsigned char *, unsigned long);
extern unsigned difference(const unsigned *, unsigned);
extern unsigned residues(const unsigned *, unsigned);
extern void offset(const unsigned *, unsigned, unsigned *);
extern unsigned search(const unsigned char *, unsigned);
extern unsigned accumulators(const unsigned *, unsigned);
extern unsigned reuse(unsigned, unsigned);
extern void arithmetic(unsigned, unsigned long, int, long, unsigned long *);

int main(void) {
    unsigned long seed = 1;
    for (unsigned k = 0; k < 10000; ++k) {
        seed = seed * 6364136223846793005UL + 1;
        unsigned long y = k == 0 ? ULONG_MAX : k == 1 ? 0 : seed;
        unsigned x = (unsigned)y;
        int a = k == 0 ? INT_MIN : (int)x;
        long b = k == 0 ? LONG_MIN : (long)y;
        unsigned long out[10], expected[] = {
            x / 7U, x % 10U, y / 7UL, y % 31UL, a / 3, a % 8, b / 7L, b % 10L,
            (x * (x + 3U) + (x ^ 2U) * (x + 4U)) >> 2, (x & 1U) + (y % 256UL)
        };
        arithmetic(x, y, a, b, out);
        if (memcmp(out, expected, sizeof(out))) return 1;
        unsigned z = k + x, c = (z * 7U + x) ^ k, e = (c + z) * 13U + c;
        if (reuse(x, k) != ((((e + k) * 3U + e) ^ (x >> 5)) + k)) return 2;
    }
    unsigned words[128], actual[128], expected[128];
    unsigned char bytes[512];
    for (unsigned i = 0; i < 128; ++i) words[i] = i % 3 ? i * 2654435761U : i;
    for (unsigned i = 0; i < 512; ++i) bytes[i] = i % 5 ? 10 : 0;
    for (unsigned n = 0; n <= 96; ++n) {
        unsigned s=0, high=0, diff=0, mod=0, count=0;
        const unsigned *p = words + 1;
        for (unsigned i = 0; i < n; ++i) {
            s += p[i];
            high += p[i] > 1000;
            mod += p[i] % 10;
            if (i) diff += p[i] ^ p[i-1];
        }
        for (unsigned i = 0; i < n; ++i) count += bytes[1+i] == 10;
        if (sum(p,n) != s+17 || above(p,n) != high || hits(bytes+1,n) != count ||
            difference(p,n) != diff || residues(p,n) != mod) return 3;
        if (n % 4 == 0 && accumulators(p,n) != s) return 4;
        for (int delta = -8; delta <= 9; ++delta) {
            memcpy(actual, words, sizeof(words));
            memcpy(expected, words, sizeof(words));
            for (unsigned i = 0; i < n; ++i) expected[9+delta+i] = expected[9+i] + 17U;
            offset(actual+9, n, actual+9+delta);
            if (memcmp(actual, expected, sizeof(actual))) return 5;
        }
    }
    bytes[27] = 255;
    bytes[13] = 254;
    if (search(bytes,0) != 0 || search(bytes,27) != 27 || search(bytes,100) != 27) return 6;
    return 0;
}
#endif
