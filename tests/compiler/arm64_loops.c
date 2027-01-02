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

unsigned long delimiter(const unsigned char *p, unsigned long n, unsigned char stop) {
    for (unsigned long i = 0; i < n; ++i) if (p[i] == stop || p[i] == '\n') return i;
    return n;
}

unsigned long classify(const unsigned char *p, unsigned long n) {
    unsigned long result = 4294967295UL;
    for (unsigned long i = 0; i < n; ++i) result += p[i] >= 128;
    return result;
}

unsigned long wide_sum(const unsigned *p, unsigned n) {
    unsigned long result = 0;
    for (unsigned i = 0; i < n; ++i) result += p[i];
    return result;
}

unsigned long sum_from(const unsigned char *p, unsigned long i, unsigned long n) {
    unsigned long s = 2;
    for (; i < n; ++i) s += p[i];
    return s + i;
}

void transform(unsigned char *dst, const unsigned char *src, unsigned long n) {
    for (unsigned long i = 0; i < n; ++i) dst[i] = src[i] ^ 165;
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

void transfer(unsigned char *dst, const unsigned char *src, unsigned long n) {
    while (n) { *dst++ = *src++; --n; }
}

long backwards(const short *p, unsigned n) {
    long sum = 0;
    p += n;
    while (n) { sum += *--p; --n; }
    return sum;
}

unsigned two_loops(unsigned n, unsigned x) {
    unsigned a = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned b = x + i, c = b * x, d = c ^ x;
        a += d;
    }
    for (unsigned j = 0; j < n; ++j) {
        unsigned e = a + j, f = e * a, g = f ^ a;
        x += g;
    }
    return a + x;
}

long signed_chain(int x, int y) {
    return (long)((x ^ y) | (int)(unsigned short)x);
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
    out[10] = y / 1000000000UL;
    out[11] = y % 4294967291UL;
    out[12] = x / 2147483649U;
    out[13] = b % 1000003L;
    out[14] = a / 65537;
    out[15] = y * 65537UL;
    out[16] = x * 256U;
}
#else
#include <limits.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern unsigned sum(const unsigned *, unsigned);
extern unsigned above(const unsigned *, unsigned);
extern unsigned hits(const unsigned char *, unsigned long);
extern unsigned difference(const unsigned *, unsigned);
extern unsigned residues(const unsigned *, unsigned);
extern void offset(const unsigned *, unsigned, unsigned *);
extern unsigned search(const unsigned char *, unsigned);
extern unsigned long delimiter(const unsigned char *, unsigned long, unsigned char);
extern unsigned long classify(const unsigned char *, unsigned long);
extern unsigned long wide_sum(const unsigned *, unsigned);
extern unsigned long sum_from(const unsigned char *, unsigned long, unsigned long);
extern void transform(unsigned char *, const unsigned char *, unsigned long);
extern unsigned accumulators(const unsigned *, unsigned);
extern unsigned reuse(unsigned, unsigned);
extern void transfer(unsigned char *, const unsigned char *, unsigned long);
extern long backwards(const short *, unsigned);
extern unsigned two_loops(unsigned, unsigned);
extern long signed_chain(int, int);
extern void arithmetic(unsigned, unsigned long, int, long, unsigned long *);

int main(void) {
    unsigned long seed = 1;
    for (unsigned k = 0; k < 10000; ++k) {
        seed = seed * 6364136223846793005UL + 1;
        unsigned long y = k == 0 ? ULONG_MAX : k == 1 ? 0 : seed;
        unsigned x = (unsigned)y;
        int a = k == 0 ? INT_MIN : (int)x;
        long b = k == 0 ? LONG_MIN : (long)y;
        unsigned long out[17], expected[] = {
            x / 7U, x % 10U, y / 7UL, y % 31UL, a / 3, a % 8, b / 7L, b % 10L,
            (x * (x + 3U) + (x ^ 2U) * (x + 4U)) >> 2, (x & 1U) + (y % 256UL),
            y / 1000000000UL, y % 4294967291UL, x / 2147483649U,
            b % 1000003L, a / 65537, y * 65537UL, x * 256U
        };
        arithmetic(x, y, a, b, out);
        if (memcmp(out, expected, sizeof(out))) return 1;
        if (signed_chain(a, (int)k) != (long)((a ^ (int)k) | (int)(unsigned short)a)) return 7;
        unsigned z = k + x, c = (z * 7U + x) ^ k, e = (c + z) * 13U + c;
        if (reuse(x, k) != ((((e + k) * 3U + e) ^ (x >> 5)) + k)) return 2;
    }
    unsigned words[128], actual[128], expected[128];
    unsigned char bytes[512];
    short signed_words[96];
    for (unsigned i = 0; i < 96; ++i) signed_words[i] = (short)(i * 1879U + 11);
    for (unsigned i = 0; i < 128; ++i) words[i] = i % 3 ? i * 2654435761U : i;
    for (unsigned i = 0; i < 512; ++i) bytes[i] = i % 5 ? 10 : 0;
    for (unsigned n = 0; n <= 96; ++n) {
        long back = 0;
        unsigned a = 0, x = 7;
        for (unsigned i = 0; i < n; ++i) {
            back += signed_words[i];
            a += (x + i) * x ^ x;
        }
        for (unsigned j = 0; j < n; ++j) x += (a + j) * a ^ a;
        if (backwards(signed_words, n) != back || two_loops(n, 7) != a + x) return 8;
        unsigned char copy[128], oracle[128];
        for (int delta = -3; delta <= 3; ++delta) {
            memcpy(copy, bytes, sizeof(copy));
            memcpy(oracle, bytes, sizeof(oracle));
            for (unsigned i = 0; i < n; ++i) oracle[4 + delta + i] = oracle[4 + i];
            transfer(copy + 4 + delta, copy + 4, n);
            if (memcmp(copy, oracle, sizeof(copy))) return 9;
        }
        unsigned s=0, high=0, diff=0, mod=0, count=0;
        unsigned long full=0, nonascii=4294967295UL;
        const unsigned *p = words + 1;
        for (unsigned i = 0; i < n; ++i) {
            s += p[i];
            full += p[i];
            nonascii += ((const unsigned char *)words)[i] >= 128;
            high += p[i] > 1000;
            mod += p[i] % 10;
            if (i) diff += p[i] ^ p[i-1];
        }
        for (unsigned i = 0; i < n; ++i) count += bytes[1+i] == 10;
        if (sum(p,n) != s+17 || above(p,n) != high || hits(bytes+1,n) != count ||
            difference(p,n) != diff || residues(p,n) != mod) return 3;
        if (n % 4 == 0 && accumulators(p,n) != s) return 4;
        if (wide_sum(p,n) != full || classify((const unsigned char *)words,n) != nonascii) return 10;
        unsigned long partial = 2 + (n < 3 ? 3 : n);
        for (unsigned i=3; i<n; ++i) partial += bytes[i];
        if (sum_from(bytes,3,n) != partial) return 13;
        for (int delta = -1; delta <= 33; ++delta) {
            unsigned char dst[144], ref[144];
            memcpy(dst, words, sizeof(dst));
            memcpy(ref, words, sizeof(ref));
            for (unsigned i = 0; i < n; ++i) ref[2+delta+i] = ref[2+i] ^ 165;
            transform(dst+2+delta, dst+2, n);
            if (memcmp(dst, ref, sizeof(dst))) return 11;
        }
        unsigned char scan[128] = {0};
        for (unsigned pos=0; pos<=n; ++pos) {
            scan[pos+1] = pos % 2 ? 255 : '\n';
            if (delimiter(scan+1,n,255) != pos) return 12;
            scan[pos+1] = 0;
        }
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
    long page = sysconf(_SC_PAGESIZE);
    if (page < 128) return 14;
    unsigned char *region = mmap(0, 2*page, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0);
    if (region == MAP_FAILED || mprotect(region+page,page,PROT_NONE)) return 15;
    for (unsigned n=0; n<=97; ++n) {
        unsigned char *end = region+page-n;
        if (delimiter(end,n,42) != n || classify(end,n) != 4294967295UL) return 16;
        transform(bytes,end,n);
        if (n && bytes[n-1] != 165) return 17;
    }
    if (munmap(region, 2*page)) return 18;
    return 0;
}
#endif
