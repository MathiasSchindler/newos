/* Raw LZMA1, lc=3 lp=0 pb=2, with an end marker and known output size.
   This experiment measures the decoder alone, not an executable runner. */
#include <stddef.h>

typedef unsigned short Prob;

typedef struct {
    const unsigned char *next;
    const unsigned char *end;
    unsigned int range;
    unsigned int code;
    int failed;
} Range;

static void normalize(Range *r) {
    if (r->range < (1U << 24)) {
        if (r->next == r->end) {
            r->failed = 1;
            return;
        }
        r->range <<= 8;
        r->code = (r->code << 8) | *r->next++;
    }
}

static unsigned int bit(Range *r, Prob *p) {
    unsigned int bound;
    normalize(r);
    bound = (r->range >> 11) * *p;
    if (r->code < bound) {
        r->range = bound;
        *p += (2048U - *p) >> 5;
        return 0U;
    }
    r->range -= bound;
    r->code -= bound;
    *p -= *p >> 5;
    return 1U;
}

static unsigned int tree(Range *r, Prob *p, unsigned int bits, int reverse) {
    unsigned int node = 1U;
    unsigned int result = 0U;
    unsigned int i;
    for (i = 0U; i < bits; ++i) {
        unsigned int b = bit(r, &p[node - 1U]);
        node = 2U * node + b;
        result |= b << i;
    }
    return reverse ? result : node - (1U << bits);
}

static unsigned int length(Range *r, Prob *p, unsigned int pos) {
    if (!bit(r, p)) return 2U + tree(r, p + 2U + 8U * pos, 3U, 0);
    if (!bit(r, p + 1)) return 10U + tree(r, p + 34U + 8U * pos, 3U, 0);
    return 18U + tree(r, p + 66U, 8U, 0);
}

static unsigned int distance(Range *r, Prob *p, unsigned int len) {
    unsigned int slot = tree(r, p + 64U * (len < 5U ? len - 2U : 3U), 6U, 0);
    unsigned int bits;
    unsigned int value;
    if (slot < 4U) return slot;
    bits = slot / 2U - 1U;
    value = (2U + (slot & 1U)) << bits;
    if (slot < 14U) return value + tree(r, p + 256U + value - slot, bits, 1);
    while (bits > 4U) {
        normalize(r);
        r->range >>= 1;
        --bits;
        if (r->code >= r->range) {
            r->code -= r->range;
            value |= 1U << bits;
        }
    }
    return value + tree(r, p + 384U, 4U, 1);
}

int expack_lzma1_decode(const unsigned char *src, size_t size, unsigned char *dst, size_t capacity) {
    /* Each probability tree is independent. Use a flat workspace to avoid
       any allocation or runtime initialization library in the size probe. */
    Prob model[48 + 48 + 48 + 2 * 322 + 400 + 8 * 768];
    Prob *is_match = model;
    Prob *rep = is_match + 48;
    Prob *short_rep = rep + 48;
    Prob *lens = short_rep + 48;
    Prob *dist = lens + 2 * 322;
    Prob *literal = dist + 400;
    unsigned int history[4] = {1U, 1U, 1U, 1U};
    unsigned int state = 0U;
    size_t pos = 0U;
    size_t i;
    Range r;

    if (size < 5U || src[0] != 0U) return -1;
    r.next = src + 5U;
    r.end = src + size;
    r.range = ~0U;
    r.code = 0U;
    r.failed = 0;
    for (i = 1U; i < 5U; ++i) r.code = (r.code << 8) | src[i];
    for (i = 0U; i < sizeof(model) / sizeof(model[0]); ++i) model[i] = 1024U;
    while (!r.failed) {
        unsigned int low = (unsigned int)pos & 3U;
        unsigned int context = state * 4U + low;
        unsigned int len;
        if (!bit(&r, is_match + context)) {
            unsigned int node = 1U;
            unsigned int match = 0U;
            int matched = state >= 7U;
            Prob *p = literal + (pos ? dst[pos - 1U] >> 5 : 0U) * 768U;
            if (pos == capacity) return -1;
            if (matched) match = dst[pos - history[0]];
            while (node < 256U) {
                unsigned int expected = (match >> 7) & 1U;
                unsigned int b = bit(&r, p + node + (matched ? (expected + 1U) * 256U : 0U));
                if (b != expected) matched = 0;
                node = node * 2U + b;
                match <<= 1;
            }
            dst[pos++] = (unsigned char)node;
            state = state < 4U ? 0U : state < 10U ? state - 3U : state - 6U;
            continue;
        }
        if (!bit(&r, rep + state)) {
            unsigned int value;
            len = length(&r, lens, low);
            value = distance(&r, dist, len);
            if (value == ~0U) {
                normalize(&r);
                return !r.failed && len == 2U && pos == capacity && r.code == 0U && r.next == r.end ? 0 : -1;
            }
            for (i = 3U; i > 0U; --i) history[i] = history[i - 1U];
            history[0] = value + 1U;
            state = state < 7U ? 7U : 10U;
        } else {
            len = 0U;
            if (bit(&r, rep + 12U + state)) {
                unsigned int slot = bit(&r, rep + 24U + state) ? 2U + bit(&r, rep + 36U + state) : 1U;
                unsigned int value = history[slot];
                for (i = slot; i > 0U; --i) history[i] = history[i - 1U];
                history[0] = value;
            } else if (!bit(&r, short_rep + context)) {
                len = 1U;
            }
            if (!len) len = length(&r, lens + 322U, low);
            state = state < 7U ? (len == 1U ? 9U : 8U) : 11U;
        }
        if (history[0] > pos || len > capacity - pos) return -1;
        while (len-- != 0U) {
            dst[pos] = dst[pos - history[0]];
            ++pos;
        }
    }
    return -1;
}
