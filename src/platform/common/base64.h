#ifndef NEWOS_PLATFORM_COMMON_BASE64_H
#define NEWOS_PLATFORM_COMMON_BASE64_H

#include <stddef.h>

static const unsigned char BASE64_ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__NCC_NEON__)) && !defined(NEWOS_BASE64_DISABLE_NEON)
#include "../../arch/aarch64/base64.h"
#define NEWOS_BASE64_NEON 1
#else
typedef struct {
    unsigned char first, second;
} Base64Pair;

typedef struct {
    Base64Pair pairs[4096];
} PlatformBase64EncodeTable;

static inline size_t platform_base64_encode_bulk(const unsigned char *input, unsigned char *out,
                                                size_t groups, const PlatformBase64EncodeTable *table) {
    for (size_t i = 0; i < groups; ++i) {
        unsigned int bits = ((unsigned int)input[0] << 16U) | ((unsigned int)input[1] << 8U) | input[2];
        Base64Pair high = table->pairs[bits >> 12U];
        Base64Pair low = table->pairs[bits & 4095U];
        out[0] = high.first;
        out[1] = high.second;
        out[2] = low.first;
        out[3] = low.second;
        input += 3U;
        out += 4U;
    }
    return groups;
}
#endif

typedef struct {
    unsigned char map[256];
#if defined(NEWOS_BASE64_NEON)
    Aarch64Base64DecodeTable bulk;
#endif
} PlatformBase64DecodeTable;

static inline void platform_base64_init_encode_table(PlatformBase64EncodeTable *table) {
#if defined(NEWOS_BASE64_NEON)
    aarch64_base64_init_encode(table, BASE64_ALPHABET);
#else
    for (unsigned int i = 0; i < 4096U; ++i) {
        table->pairs[i].first = BASE64_ALPHABET[i >> 6U];
        table->pairs[i].second = BASE64_ALPHABET[i & 63U];
    }
#endif
}

static inline void platform_base64_init_decode_table(PlatformBase64DecodeTable *table) {
    for (unsigned int i = 0; i < 256U; ++i) table->map[i] = 255U;
    for (unsigned int i = 0; i < 64U; ++i) table->map[BASE64_ALPHABET[i]] = (unsigned char)i;
#if defined(NEWOS_BASE64_NEON)
    aarch64_base64_init_decode(&table->bulk, table->map);
#endif
}

/* A null table selects scalar encoding for short runs and padded tails. */
static void platform_base64_encode_triplets(const unsigned char *input, unsigned char *out,
                                           size_t groups, const PlatformBase64EncodeTable *table) {
    if (table) {
        size_t done = platform_base64_encode_bulk(input, out, groups, table);
        input += done * 3U;
        out += done * 4U;
        groups -= done;
    }
    while (groups != 0U) {
        unsigned int bits = ((unsigned int)input[0] << 16U) | ((unsigned int)input[1] << 8U) | input[2];
        out[0] = BASE64_ALPHABET[bits >> 18U];
        out[1] = BASE64_ALPHABET[(bits >> 12U) & 63U];
        out[2] = BASE64_ALPHABET[(bits >> 6U) & 63U];
        out[3] = BASE64_ALPHABET[bits & 63U];
        input += 3U;
        out += 4U;
        --groups;
    }
}

/* Return the number of complete alphabet-only quartets, leaving padding and whitespace to the caller. */
static inline size_t platform_base64_decode_quartets(const unsigned char *input, unsigned char *out,
                                                    size_t groups, const PlatformBase64DecodeTable *table, int bulk) {
    const unsigned char *map = table->map;
    size_t done = 0U;
#if defined(NEWOS_BASE64_NEON)
    if (bulk) done = platform_base64_decode_bulk(input, out, groups, &table->bulk);
#else
    (void)bulk;
#endif
    while (done < groups) {
        unsigned int a = map[input[4U * done]], b = map[input[4U * done + 1U]];
        unsigned int c = map[input[4U * done + 2U]], d = map[input[4U * done + 3U]];
        if ((a | b | c | d) >= 64U) break;
        out[3U * done] = (unsigned char)((a << 2U) | (b >> 4U));
        out[3U * done + 1U] = (unsigned char)((b << 4U) | (c >> 2U));
        out[3U * done + 2U] = (unsigned char)((c << 6U) | d);
        ++done;
    }
    return done;
}

#endif
