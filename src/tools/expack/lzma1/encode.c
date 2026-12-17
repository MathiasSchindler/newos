#include "runtime.h"
#include "lzma1.h"

#define MATCH_MAX 273U
#define HASH_SIZE 65536U
#define TREE_DEPTH 64U
#define HORIZON 1024U
#define REFRESH_AFTER 64U
#define LONG_MATCH 64U
#define PRICE_BIT 64U

typedef struct {
    unsigned int range;
    unsigned long long low;
    unsigned int cache;
    size_t pending;
    unsigned char *output;
    size_t capacity;
    size_t used;
    int failed;
    int pricing;
    unsigned short prices[2048];
    unsigned short length_prices[2U * LZMA1_POSITIONS][LONG_MATCH];
    Prob model[LZMA1_PROBS];
} Encoder;

typedef struct {
    unsigned int price;
    unsigned int state;
    unsigned int history[4];
    unsigned int from;
    unsigned int next;
    unsigned int distance;
} Path;

typedef struct {
    unsigned int smaller;
    unsigned int larger;
} Links;

typedef struct {
    unsigned int pair[HASH_SIZE];
    unsigned int triple[HASH_SIZE];
    unsigned int head[HASH_SIZE];
    Links *links;
} Matches;

/* Delay a run of 0xff bytes until the high byte can no longer carry. */
static void shift_low(Encoder *e) {
    unsigned int low = (unsigned int)e->low;
    unsigned int carry = (unsigned int)(e->low >> 32);
    if (low < 0xff000000U || carry) {
        if (e->pending > e->capacity - e->used) {
            e->failed = 1;
            return;
        }
        do {
            e->output[e->used++] = (unsigned char)(e->cache + carry);
            e->cache = 255U;
        } while (--e->pending);
        e->cache = low >> 24;
    }
    ++e->pending;
    e->low = low << 8;
}

static void normalize(Encoder *e) {
    if (e->range < (1U << 24)) {
        e->range <<= 8;
        shift_low(e);
    }
}

/* Pricing and emitting use exactly the same decision trees. Only emission
   adapts the model; a parse window sees a frozen probability snapshot. */
static unsigned int bit(Encoder *e, Prob *p, unsigned int b) {
    unsigned int bound;
    if (e->pricing) return e->prices[b ? 2048U - *p : *p];
    bound = (e->range >> 11) * *p;
    if (b) {
        e->low += bound;
        e->range -= bound;
        *p -= *p >> 5;
    } else {
        e->range = bound;
        *p += (2048U - *p) >> 5;
    }
    normalize(e);
    return 0U;
}

static unsigned int tree(Encoder *e, Prob *p, unsigned int bits, int reverse, unsigned int value) {
    unsigned int node = 1U;
    unsigned int cost = 0U;
    unsigned int i;
    for (i = 0U; i < bits; ++i) {
        unsigned int b = (value >> (reverse ? i : bits - i - 1U)) & 1U;
        cost += bit(e, p + node - 1U, b);
        node = 2U * node + b;
    }
    return cost;
}

static unsigned int length(Encoder *e, int repeat, unsigned int pos, unsigned int len) {
    Prob *p = e->model + LZMA1_LENGTH + (repeat ? LZMA1_LENGTH_PROBS : 0U);
    unsigned int cost = bit(e, p, len >= 10U);
    if (len < 10U) return cost + tree(e, p + 2U + pos * 8U, 3U, 0, len - 2U);
    cost += bit(e, p + 1, len >= 18U);
    if (len < 18U) return cost + tree(e, p + LZMA1_LENGTH_MID + pos * 8U, 3U, 0, len - 10U);
    return cost + tree(e, p + LZMA1_LENGTH_HIGH, 8U, 0, len - 18U);
}

static unsigned int distance(Encoder *e, unsigned int len, unsigned int value) {
    Prob *p = e->model + LZMA1_DISTANCE;
    unsigned int bits = 0U;
    unsigned int slot = value;
    unsigned int cost;
    if (value >= 4U) {
        while ((value >> bits) >= 1024U) bits += 8U;
        while ((value >> bits) >= 4U) ++bits;
        slot = (bits + 1U) * 2U + ((value >> bits) & 1U);
    }
    cost = tree(e, p + 64U * (len < 5U ? len - 2U : 3U), 6U, 0, slot);
    if (slot < 4U) return cost;
    if (slot < 14U) {
        unsigned int base = (2U + (slot & 1U)) << bits;
        return cost + tree(e, p + 256U + base - slot, bits, 1, value);
    }
    if (e->pricing) {
        cost += (bits - 4U) * PRICE_BIT;
    } else {
        while (bits > 4U) {
            e->range >>= 1;
            --bits;
            if ((value >> bits) & 1U) e->low += e->range;
            normalize(e);
        }
    }
    return cost + tree(e, p + 384U, 4U, 1, value);
}

static unsigned int literal(Encoder *e, const Path *path, const unsigned char *src, size_t pos) {
    Prob *p = e->model + LZMA1_LITERAL + (pos ? src[pos - 1U] >> 5 : 0U) * 768U;
    unsigned int cost = bit(e, e->model + path->state * LZMA1_POSITIONS + (pos & LZMA1_POS_MASK), 0U);
    unsigned int node = 1U;
    int matched = path->state >= 7U;
    unsigned int match = matched ? src[pos - path->history[0]] : 0U;
    unsigned int i;
    for (i = 8U; i > 0U; --i) {
        unsigned int b = (src[pos] >> (i - 1U)) & 1U;
        unsigned int expected = (match >> (i - 1U)) & 1U;
        cost += bit(e, p + node + (matched ? (expected + 1U) * 256U : 0U), b);
        if (expected != b) matched = 0;
        node = 2U * node + b;
    }
    return cost;
}

static unsigned int match_header(Encoder *e, unsigned int state, unsigned int pos,
                                 unsigned int slot, unsigned int len) {
    Prob *p = e->model + LZMA1_REP + state;
    unsigned int context = state * LZMA1_POSITIONS + pos;
    unsigned int cost = bit(e, e->model + context, 1U);
    cost += bit(e, p, slot < 4U);
    if (slot == 4U) return cost;
    cost += bit(e, p + 12U, slot != 0U);
    if (!slot) return cost + bit(e, e->model + LZMA1_SHORT_REP + context, len != 1U);
    cost += bit(e, p + 24U, slot != 1U);
    if (slot >= 2U) cost += bit(e, p + 36U, slot == 3U);
    return cost;
}

static unsigned int rep_slot(const Path *path, unsigned int dist) {
    unsigned int slot;
    for (slot = 0U; slot < 4U; ++slot) {
        if (path->history[slot] == dist) break;
    }
    return slot;
}

static void relax(Path *paths, unsigned int at, unsigned int len, unsigned int dist,
                  unsigned int slot, unsigned int bits) {
    Path *from = &paths[at];
    Path *to = &paths[at + len];
    unsigned int state = from->state;
    unsigned int i;
    if (from->price + bits >= to->price) return;
    to->price = from->price + bits;
    to->from = at;
    to->distance = dist;
    if (!dist) to->state = state < 4U ? 0U : state < 10U ? state - 3U : state - 6U;
    else if (slot == 4U) to->state = state < 7U ? 7U : 10U;
    else to->state = state < 7U ? (len == 1U ? 9U : 8U) : 11U;
    for (i = 0U; i < 4U; ++i) to->history[i] = from->history[i];
    if (dist) {
        for (i = slot < 4U ? slot : 3U; i > 0U; --i) to->history[i] = from->history[i - 1U];
        to->history[0] = dist;
    }
}

static unsigned int match_length(const unsigned char *src, unsigned int pos, unsigned int dist, unsigned int limit) {
    unsigned int len = 0U;
    while (len < limit && src[pos + len] == src[pos - dist + len]) ++len;
    return len;
}

static unsigned int hash_prefix(const unsigned char *s, unsigned int count) {
    unsigned int key = ((unsigned int)s[0] << 16) | ((unsigned int)s[1] << 8) | s[2];
    if (count == 4U) key = (key << 8) | s[3];
    return (key * 2654435761U) >> 16;
}

static void offer(Encoder *e, Path *paths, unsigned int at, unsigned int low, unsigned int slot,
                  unsigned int dist, unsigned int start, unsigned int end) {
    unsigned int header = match_header(e, paths[at].state, low, slot, end);
    unsigned short *prices = e->length_prices[low + (slot < 4U ? LZMA1_POSITIONS : 0U)];
    unsigned int extra = 0U;
    unsigned int len;
    if (end >= LONG_MATCH) {
        /* The window stops here, so no shorter prefix will be extended. */
        if (slot == 4U) extra = distance(e, end, dist - 1U);
        relax(paths, at, end, dist, slot, header + extra + length(e, slot < 4U, low, end));
        return;
    }
    for (len = start; len <= end; ++len) {
        if (slot == 4U && (len == start || len <= 5U)) extra = distance(e, len, dist - 1U);
        if (!prices[len]) prices[len] = (unsigned short)length(e, slot < 4U, low, len);
        relax(paths, at, len, dist, slot, header + extra + prices[len]);
    }
}

/* Make the new suffix the root of its hash bucket, splitting the old tree
   around it. Both sides share at least min(lower, upper) bytes with it.
   A zero limit indexes skipped positions without pricing any matches. */
static unsigned int index_match(Matches *m, const unsigned char *src, unsigned int size,
                                unsigned int pos, Encoder *e, Path *paths, unsigned int at,
                                unsigned int longest, unsigned int limit) {
    unsigned int key;
    unsigned int ref;
    unsigned int depth = 0U;
    unsigned int lower = 0U;
    unsigned int upper = 0U;
    Links *root = &m->links[pos % LZMA1_DICTIONARY];
    unsigned int *smaller = &root->smaller;
    unsigned int *larger = &root->larger;
    unsigned int max = size - pos < MATCH_MAX ? size - pos : MATCH_MAX;
    if (max >= 2U) m->pair[src[pos] * 256U + src[pos + 1U]] = pos + 1U;
    if (max >= 3U) m->triple[hash_prefix(src + pos, 3U)] = pos + 1U;
    if (max < 4U) return longest;
    key = hash_prefix(src + pos, 4U);
    ref = m->head[key];
    m->head[key] = pos + 1U;
    while (ref && depth++ < TREE_DEPTH) {
        unsigned int dist = pos + 1U - ref;
        unsigned int len = lower < upper ? lower : upper;
        unsigned int use;
        Links *links;
        if (dist > LZMA1_DICTIONARY) break;
        while (len < max && src[pos + len] == src[pos - dist + len]) ++len;
        use = len < limit ? len : limit;
        if (use >= 4U && use > longest) {
            offer(e, paths, at, pos & LZMA1_POS_MASK, 4U, dist, longest < 4U ? 4U : longest + 1U, use);
            longest = use;
        }
        /* The oldest legal match aliases the new root in the ring. */
        if (dist == LZMA1_DICTIONARY) break;
        links = &m->links[(ref - 1U) % LZMA1_DICTIONARY];
        if (len == max) {
            *smaller = links->smaller;
            *larger = links->larger;
            return longest;
        }
        if (src[pos - dist + len] < src[pos + len]) {
            *smaller = ref;
            smaller = &links->larger;
            ref = *smaller;
            lower = len;
        } else {
            *larger = ref;
            larger = &links->smaller;
            ref = *larger;
            upper = len;
        }
    }
    *smaller = 0U;
    *larger = 0U;
    return longest;
}

/* Keep the cheapest history reaching each byte. A long match ends the
   window early, avoiding quadratic work inside runs of repeated bytes. */
static unsigned int plan(Encoder *e, Matches *m, const unsigned char *src, unsigned int size,
                         unsigned int base, Path *paths) {
    unsigned int end = size - base < HORIZON ? size - base : HORIZON;
    unsigned int frontier = REFRESH_AFTER;
    unsigned int at;
    paths[0].price = 0U;
    rt_memset(e->length_prices, 0, sizeof(e->length_prices));
    for (at = 1U; at <= end; ++at) paths[at].price = ~0U;
    e->pricing = 1;
    for (at = 0U; at < end; ++at) {
        Path *path = &paths[at];
        unsigned int pos = base + at;
        unsigned int low = pos & LZMA1_POS_MASK;
        unsigned int limit = end - at < MATCH_MAX ? end - at : MATCH_MAX;
        unsigned int longest = 1U;
        unsigned int slot;
        relax(paths, at, 1U, 0U, 0U, literal(e, path, src, pos));
        for (slot = 0U; slot < 4U; ++slot) {
            unsigned int dist = path->history[slot];
            unsigned int len;
            if (dist > pos || rep_slot(path, dist) != slot) continue;
            len = match_length(src, pos, dist, limit);
            if (slot == 0U && len != 0U)
                relax(paths, at, 1U, dist, slot, match_header(e, path->state, low, slot, 1U));
            if (len >= 2U) offer(e, paths, at, low, slot, dist, 2U, len);
            if (len > longest) longest = len;
        }
        if (limit >= 2U && longest < 2U) {
            unsigned int ref = m->pair[src[pos] * 256U + src[pos + 1U]];
            if (ref && pos + 1U - ref <= LZMA1_DICTIONARY) {
                offer(e, paths, at, low, 4U, pos + 1U - ref, 2U, 2U);
                longest = 2U;
            }
        }
        if (limit >= 3U && longest < 3U) {
            unsigned int ref = m->triple[hash_prefix(src + pos, 3U)];
            unsigned int dist = pos + 1U - ref;
            if (ref && dist <= LZMA1_DICTIONARY && match_length(src, pos, dist, 3U) == 3U) {
                offer(e, paths, at, low, 4U, dist, 3U, 3U);
                longest = 3U;
            }
        }
        longest = index_match(m, src, size, pos, e, paths, at, longest, limit);
        if (longest >= LONG_MATCH) {
            unsigned int i;
            end = at + longest;
            for (i = at + 1U; i < end; ++i) index_match(m, src, size, base + i, e, paths, at, 0U, 0U);
            break;
        }
        /* Refresh the frozen probabilities at a gap between matches rather
           than forcing a match to split at a fixed window boundary. */
        if (at + longest > frontier) frontier = at + longest;
        if (at + 1U == frontier) {
            end = frontier;
            break;
        }
    }
    for (at = end; at != 0U; at = paths[at].from) paths[paths[at].from].next = at;
    e->pricing = 0;
    return end;
}

static void init_encoder(Encoder *e, unsigned char *dst, size_t capacity) {
    unsigned int i;
    e->range = ~0U;
    e->low = 0ULL;
    e->cache = 0U;
    e->pending = 1U;
    e->output = dst;
    e->capacity = capacity;
    e->used = 0U;
    e->failed = 0;
    for (i = 0U; i < LZMA1_PROBS; ++i) e->model[i] = 1024U;
    /* Approximate -log2(p / 2048) in 1/64-bit units without libm. */
    for (i = 1U; i < 2048U; ++i) {
        unsigned int p = i;
        unsigned int price = PRICE_BIT;
        unsigned int fraction;
        while (p < 1024U) {
            price += PRICE_BIT;
            p <<= 1;
        }
        p <<= 5;
        for (fraction = PRICE_BIT / 2U; fraction; fraction >>= 1) {
            p = (p * p) >> 15;
            if (p >= 65536U) {
                p >>= 1;
                price -= fraction;
            }
        }
        e->prices[i] = (unsigned short)price;
    }
}

int expack_lzma1_encode(const unsigned char *src, size_t size, unsigned char *dst,
                        size_t capacity, size_t *written) {
    Encoder e;
    Path paths[HORIZON + 1U];
    Matches *m;
    unsigned int base = 0U;
    unsigned int i;
    if (!written) return -1;
    *written = 0U;
    if ((!src && size) || !dst || size > 0xffffffffU || capacity < 10U) return -1;
    m = (Matches *)rt_malloc(sizeof(*m));
    if (!m) return -1;
    rt_memset(m, 0, sizeof(*m));
    m->links = (Links *)rt_malloc_array(size < LZMA1_DICTIONARY ? size + 1U : LZMA1_DICTIONARY,
                                       sizeof(*m->links));
    if (!m->links) {
        rt_free(m);
        return -1;
    }
    init_encoder(&e, dst, capacity);
    paths[0].state = 0U;
    for (i = 0U; i < 4U; ++i) paths[0].history[i] = 1U;
    while (base < size && !e.failed) {
        unsigned int end = plan(&e, m, src, (unsigned int)size, base, paths);
        unsigned int at;
        for (at = 0U; at < end; at = paths[at].next) {
            Path *path = &paths[at];
            unsigned int dist = paths[path->next].distance;
            unsigned int len = path->next - at;
            unsigned int low = (base + at) & LZMA1_POS_MASK;
            if (dist == 0U) {
                literal(&e, path, src, base + at);
            } else {
                unsigned int slot = rep_slot(path, dist);
                match_header(&e, path->state, low, slot, len);
                if (len > 1U) length(&e, slot < 4U, low, len);
                if (slot == 4U) distance(&e, len, dist - 1U);
            }
        }
        paths[0] = paths[end];
        base += end;
    }
    rt_free(m->links);
    rt_free(m);
    if (e.failed) return -1;
    e.pricing = 0;
    match_header(&e, paths[0].state, base & LZMA1_POS_MASK, 4U, 2U);
    length(&e, 0, base & LZMA1_POS_MASK, 2U);
    distance(&e, 2U, LZMA1_END);
    for (i = 0U; i < 5U; ++i) shift_low(&e);
    if (e.failed) return -1;
    *written = e.used;
    return 0;
}
