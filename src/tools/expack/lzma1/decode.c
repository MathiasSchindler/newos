#include "lzma1.h"

typedef struct {
    const unsigned char *next;
    const unsigned char *end;
    unsigned int range;
    unsigned int code;
    int failed;
} Range;

static void decode_normalize(Range *r) {
    if (r->range < (1U << 24)) {
        if (r->next == r->end) {
            r->failed = 1;
            return;
        }
        r->range <<= 8;
        r->code = (r->code << 8) | *r->next++;
    }
}

static unsigned int decode_bit(Range *r, Prob *p) {
    unsigned int bound;
    unsigned int b;
    unsigned int prob;
    unsigned int mask;
    decode_normalize(r);
    prob = *p;
    bound = (r->range >> 11) * prob;
    b = r->code >= bound;
    /* Select the subrange and adapt toward 0 or 2048 without branching
       on the decoded bit. Keep the two rounding directions distinct. */
    mask = 0U - b;
    r->range = ((r->range - bound) & mask) | (bound & ~mask);
    r->code -= bound & mask;
    *p = (Prob)(prob + (((2048U - prob) >> 5) & ~mask) - ((prob >> 5) & mask));
    return b;
}

static unsigned int decode_tree(Range *r, Prob *p, unsigned int bits, int reverse) {
    unsigned int node = 1U;
    unsigned int result = 0U;
    unsigned int i;
    for (i = 0U; i < bits; ++i) {
        unsigned int b = decode_bit(r, &p[node - 1U]);
        node = 2U * node + b;
        result |= b << i;
    }
    return reverse ? result : node - (1U << bits);
}

static unsigned int decode_length(Range *r, Prob *p, unsigned int pos) {
    if (!decode_bit(r, p)) return 2U + decode_tree(r, p + 2U + 8U * pos, 3U, 0);
    if (!decode_bit(r, p + 1)) return 10U + decode_tree(r, p + LZMA1_LENGTH_MID + 8U * pos, 3U, 0);
    return 18U + decode_tree(r, p + LZMA1_LENGTH_HIGH, 8U, 0);
}

static unsigned int decode_distance(Range *r, Prob *p, unsigned int len) {
    unsigned int slot = decode_tree(r, p + 64U * (len < 5U ? len - 2U : 3U), 6U, 0);
    unsigned int bits;
    unsigned int value;
    if (slot < 4U) return slot;
    bits = slot / 2U - 1U;
    value = (2U + (slot & 1U)) << bits;
    if (slot < 14U) return value + decode_tree(r, p + 256U + value - slot, bits, 1);
    while (bits > 4U) {
        decode_normalize(r);
        r->range >>= 1;
        --bits;
        if (r->code >= r->range) {
            r->code -= r->range;
            value |= 1U << bits;
        }
    }
    return value + decode_tree(r, p + 384U, 4U, 1);
}

int expack_lzma1_decode(const unsigned char *src, size_t size, unsigned char *dst, size_t capacity) {
    /* Each probability tree is independent. Use a flat workspace to avoid
       any allocation or runtime initialization library in the runner. */
    Prob model[LZMA1_PROBS];
    Prob *is_match = model;
    Prob *rep = model + LZMA1_REP;
    Prob *short_rep = model + LZMA1_SHORT_REP;
    Prob *lens = model + LZMA1_LENGTH;
    Prob *dist = model + LZMA1_DISTANCE;
    Prob *literal = model + LZMA1_LITERAL;
    unsigned int history[4] = {1U, 1U, 1U, 1U};
    unsigned int state = 0U;
    size_t pos = 0U;
    size_t i;
    Range r;

    if (!src || (!dst && capacity) || size < 5U || src[0] != 0U) return -1;
    r.next = src + 5U;
    r.end = src + size;
    r.range = ~0U;
    r.code = 0U;
    r.failed = 0;
    for (i = 1U; i < 5U; ++i) r.code = (r.code << 8) | src[i];
    for (i = 0U; i < sizeof(model) / sizeof(model[0]); ++i) model[i] = 1024U;
    while (!r.failed) {
        unsigned int low = (unsigned int)pos & LZMA1_POS_MASK;
        unsigned int context = state * LZMA1_POSITIONS + low;
        unsigned int len;
        if (!decode_bit(&r, is_match + context)) {
            unsigned int node = 1U;
            unsigned int match = 0U;
            int matched = state >= 7U;
            Prob *p = literal + (pos ? dst[pos - 1U] >> 5 : 0U) * 768U;
            if (pos == capacity) return -1;
            if (matched) match = dst[pos - history[0]];
            while (node < 256U) {
                unsigned int expected = (match >> 7) & 1U;
                unsigned int b = decode_bit(&r, p + node + (matched ? (expected + 1U) * 256U : 0U));
                if (b != expected) matched = 0;
                node = node * 2U + b;
                match <<= 1;
            }
            dst[pos++] = (unsigned char)node;
            state = state < 4U ? 0U : state < 10U ? state - 3U : state - 6U;
            continue;
        }
        if (!decode_bit(&r, rep + state)) {
            unsigned int value;
            len = decode_length(&r, lens, low);
            value = decode_distance(&r, dist, len);
            if (value == LZMA1_END) {
                decode_normalize(&r);
                return !r.failed && len == 2U && pos == capacity && r.code == 0U && r.next == r.end ? 0 : -1;
            }
            for (i = 3U; i > 0U; --i) history[i] = history[i - 1U];
            history[0] = value + 1U;
            state = state < 7U ? 7U : 10U;
        } else {
            len = 0U;
            if (decode_bit(&r, rep + 12U + state)) {
                unsigned int slot = decode_bit(&r, rep + 24U + state) ? 2U + decode_bit(&r, rep + 36U + state) : 1U;
                unsigned int value = history[slot];
                for (i = slot; i > 0U; --i) history[i] = history[i - 1U];
                history[0] = value;
            } else if (!decode_bit(&r, short_rep + context)) {
                len = 1U;
            }
            if (!len) len = decode_length(&r, lens + LZMA1_LENGTH_PROBS, low);
            state = state < 7U ? (len == 1U ? 9U : 8U) : 11U;
        }
        if (history[0] > pos || history[0] > LZMA1_DICTIONARY || len > capacity - pos) return -1;
        while (len-- != 0U) {
            dst[pos] = dst[pos - history[0]];
            ++pos;
        }
    }
    return -1;
}
