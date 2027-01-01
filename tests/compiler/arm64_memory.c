/* Compile this oracle independently of the ncc-built memory object. */
#include "runtime.h"

static unsigned char a[320], b[320];

int main(void) {
    for (size_t i = 0; i < sizeof(a); ++i) a[i] = (unsigned char)(i * 73 + 17);
    for (size_t n = 0; n <= 257; ++n) {
        for (size_t start = 1; start <= 8; ++start) {
            unsigned char *out = b + start;
            const unsigned char *in = a + 9 - start;
            out[-1] = out[n] = 91;
            if (memset(out, 0x1a5, n) != out) return 1;
            for (size_t i = 0; i < n; ++i) if (out[i] != 0xa5) return 2;
            if (out[-1] != 91 || out[n] != 91) return 3;
            if (memcpy(out, in, n) != out || memcmp(out, in, n)) return 4;
            for (size_t i = 0; i < n; ++i) if (out[i] != in[i]) return 5;
            if (out[-1] != 91 || out[n] != 91) return 6;
            if (n) {
                size_t pos = (n / 2 + start) % n;
                if (rt_find_byte(out, n, in[pos]) != pos) return 7;
                out[pos] ^= 255;
                if (memcmp(out, in, n) != (int)out[pos] - (int)in[pos]) return 8;
            }
            if (rt_find_byte(in, n, in[n]) != (n < 256 ? n : n - 256)) return 9;
            for (size_t i = 0; i < sizeof(b); ++i) b[i] = a[i];
            if (memmove(b + start, b, n) != b + start) return 10;
            for (size_t i = 0; i < sizeof(b); ++i)
                if (b[i] != a[i >= start && i < start + n ? i - start : i]) return 11;
            if (memmove(b, b + start, n) != b) return 12;
            for (size_t i = 0; i < n; ++i) if (b[i] != a[i]) return 13;
        }
    }
    return 0;
}
