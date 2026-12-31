#include "runtime.h"
#include "tool_util.h"
#include "tool_json_parser.h"
#include "compression/lzss.h"

static int check(int condition, const char *description) {
    if (condition) return 0;
    rt_write_cstr(2, "FAIL: ");
    rt_write_line(2, description);
    return 1;
}

static int lzss_case(void) {
    static unsigned char input[262161];
    static unsigned char packed[300000];
    static unsigned char decoded[sizeof(input)];
    static const size_t sizes[] = {16401U, sizeof(input)};
    size_t i;
    unsigned int profile;
    int failures = 0;

    for (i = 0U; i < sizeof(input); ++i) {
        input[i] = (unsigned char)((i % 8192U) * 37U + (i % 8192U) / 251U);
    }
    for (profile = 0U; profile <= COMPRESSION_LZSS_PROFILE_LONG_MATCH; ++profile) {
        /* Exercise ring wraparound and the bounded-memory lazy path. */
        for (i = 0U; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            size_t n = sizes[i];
            size_t size;
            size_t written;
            failures += check(compression_lzss_compress_profile(profile, input, n, packed, sizeof(packed), &size) == 0 &&
                              size < n && compression_lzss_decompress_profile(profile, packed, size, decoded, n, &written) == 0 &&
                              written == n && memcmp(decoded, input, n) == 0,
                              "indexed LZSS round-trip across window and parser boundaries");
        }
    }
    return failures;
}

static int json_case(void) {
    const char *text = "{\"name\":\"\\uD83C\\uDF33\",\"nul\":\"\\u0000\","
                       "\"n\":18446744073709551615,\"bad\":18446744073709551616}";
    static const char invalid[][9] = {
        "[1,]", "01", "1e+", "\"\\q\"", "\"\\uD800\"", "\"\xc0\xaf\""
    };
    ToolJson json;
    ToolByteBuffer quoted;
    char decoded[8], long_text[301];
    unsigned long long number;
    size_t i;
    int failures = 0;
    if (tool_json_parse(&json, text, rt_strlen(text)) != 0)
        return check(0, "strict nested JSON parses");
    failures += check(tool_json_string(&json, tool_json_get(&json, 0, "name"),
                                      decoded, sizeof(decoded)) == 0 &&
                      rt_strcmp(decoded, "\xf0\x9f\x8c\xb3") == 0 &&
                      tool_json_string(&json, tool_json_get(&json, 0, "name"), decoded, 4U) != 0,
                      "surrogate pairs decode and require space for the terminator");
    failures += check(tool_json_string(&json, tool_json_get(&json, 0, "nul"),
                                      decoded, sizeof(decoded)) != 0 &&
                      tool_json_uint(&json, tool_json_get(&json, 0, "n"), &number) == 0 &&
                      number == ~0ULL &&
                      tool_json_uint(&json, tool_json_get(&json, 0, "bad"), &number) != 0,
                      "decoded NUL and unsigned overflow are rejected");
    tool_json_free(&json);
    for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        int result = tool_json_parse(&json, invalid[i], rt_strlen(invalid[i]));
        failures += check(result != 0 && json.tokens.data == 0 && json.tokens.count == 0,
                          "invalid JSON frees owned tokens");
        tool_json_free(&json);
    }
    rt_memset(long_text, 'x', sizeof(long_text) - 1U);
    long_text[sizeof(long_text) - 1U] = '\0';
    tool_byte_buffer_init(&quoted);
    if (tool_json_append_string(&quoted, long_text) != 0 ||
        tool_json_parse(&json, (const char *)quoted.data, quoted.size) != 0) {
        failures += check(0, "long JSON value fixture");
    } else {
        char *copy = tool_json_dup_string(&json, 0, 300U);
        failures += check(!tool_json_equals(&json, 0, long_text) &&
                          tool_json_equals_alloc(&json, 0, long_text) &&
                          copy != 0 && rt_strcmp(copy, long_text) == 0,
                          "short and allocating comparisons retain distinct contracts");
        rt_free(copy);
        copy = tool_json_dup_string(&json, 0, (size_t)-1);
        failures += check(copy != 0 && tool_json_dup_string(&json, 0, 299U) == 0,
                          "string byte budgets reject excess without multiplication overflow");
        rt_free(copy);
        tool_json_free(&json);
    }
    quoted.size = 0;
    failures += check(tool_json_append_string(&quoted, "\"\\\n\r\t\b\f") == 0 &&
                      quoted.size == sizeof("\"\\\"\\\\\\n\\r\\t\\u0008\\u000c\"") - 1U &&
                      memcmp(quoted.data, "\"\\\"\\\\\\n\\r\\t\\u0008\\u000c\"", quoted.size) == 0,
                      "buffered JSON escaping preserves the exact wire format");
    {
        char nested[132];
        for (i = 0; i < 64U; i++) nested[i] = '[';
        nested[64] = '0';
        for (i = 65U; i < 129U; i++) nested[i] = ']';
        failures += check(tool_json_parse(&json, nested, 129U) == 0,
                          "JSON depth 64 is accepted");
        tool_json_free(&json);
        nested[64] = '[';
        nested[65] = '0';
        for (i = 66U; i < 131U; i++) nested[i] = ']';
        failures += check(tool_json_parse(&json, nested, 131U) != 0,
                          "JSON depth 65 is rejected");
        tool_json_free(&json);
    }
    quoted.size = 0;
    if (tool_byte_buffer_append_char(&quoted, '[') != 0) {
        failures += check(0, "token budget fixture");
    } else {
        for (i = 0; i < 1999999U; i++) {
            if (tool_byte_buffer_append_cstr(&quoted, i == 0 ? "0" : ",0") != 0) break;
        }
        if (i != 1999999U || tool_byte_buffer_append_char(&quoted, ']') != 0) {
            failures += check(0, "token budget fixture");
        } else {
            failures += check(tool_json_parse(&json, (const char *)quoted.data, quoted.size) == 0 &&
                              json.tokens.count == 2000000U, "two million JSON tokens are accepted");
            tool_json_free(&json);
            quoted.size--;
            if (tool_byte_buffer_append_cstr(&quoted, ",0]") != 0)
                failures += check(0, "token overflow fixture");
            else
                failures += check(tool_json_parse(&json, (const char *)quoted.data, quoted.size) != 0,
                                  "token two million and one is rejected");
            tool_json_free(&json);
        }
    }
    tool_byte_buffer_free(&quoted);
    return failures;
}

static int heap_case(void) {
    static const size_t sizes[] = {1, 16, 17, 32, 33, 65, 129, 257, 513, 1025, 2048, 2049};
    unsigned char *slots[137] = {0};
    size_t lengths[137];
    size_t page = platform_page_size();
    int ok = 1;
    for (size_t pass = 0; pass < 3 && ok; ++pass) {
        for (size_t i = 0; i < 137; ++i) {
            size_t n = pass == 1 ? sizes[i % (sizeof(sizes) / sizeof(sizes[0]))] :
                       2049 + ((i + pass) % 4) * page;
            slots[i] = rt_malloc(n);
            if (!slots[i]) { ok = 0; break; }
            lengths[i] = n;
            memset(slots[i], (int)i, n);
        }
        for (size_t i = 0; ok && i < 137; ++i) {
            size_t n = lengths[i];
            unsigned char *grown = rt_realloc(slots[i], n + 1);
            if (!grown) { ok = 0; break; }
            slots[i] = grown;
            ok = grown[0] == i && grown[n - 1] == i;
            grown[n] = (unsigned char)(i + 1);
        }
        for (size_t i = 0; i < 137; ++i) {
            size_t j = i * 37 % 137;
            if (ok && slots[j][lengths[j]] != j + 1) ok = 0;
            rt_free(slots[j]);
            slots[j] = 0;
        }
    }
    return check(ok, "mixed cached mappings and class-boundary reallocations retain distinct payloads");
}

static int literal_case(void) {
    ToolRegexPattern pattern;
    size_t start, end, length;
    char out[40];
    int failures = 0;
    failures += check(!tool_regex_prepare_literal(&pattern, "aab", 3, 0) &&
                      tool_regex_search_prepared(&pattern, "xaaab", 1, &start, &end) == 1 &&
                      start == 2 && end == 5 &&
                      !tool_regex_search_prepared(&pattern, "xaa", 1, &start, &end),
                      "short literal fallback includes overlapping candidates and respects the terminator");
    failures += check(!tool_regex_prepare_literal(&pattern, "a\0b", 3, 0) &&
                      !tool_regex_search_prepared(&pattern, "a", 0, &start, &end),
                      "explicit-length literal cannot cross the subject terminator");
    failures += check(!tool_regex_prepare_literal(&pattern, "AB", 2, 1) &&
                      !tool_regex_replace_prepared(&pattern, "&:\\0:\\1", "abAB", 1,
                                                   out, sizeof(out), 0, &length) &&
                      length == 12 && !rt_strcmp(out, "ab:ab:AB:AB:"),
                      "folded literal replacement preserves the matched spelling and no other captures");
    failures += check(!tool_regex_prepare(&pattern, "a.") &&
                      !tool_regex_replace_prepared(&pattern, "<\\0>", "abac", 1, out, 9, 0, &length) &&
                      length == 8 && !rt_strcmp(out, "<ab><ac>") &&
                      tool_regex_replace_prepared(&pattern, "<\\0>", "abac", 1, out, 8, 0, 0) == TOOL_REGEX_OUTPUT_FULL,
                      "dot replacement capture and exact output capacity");
    return failures;
}

static int arena_case(void) {
    RtArena arena;
    size_t page = platform_page_size();
    rt_arena_init(&arena, page - 64);
    unsigned char *oldest = rt_arena_alloc(&arena, page - 64);
    unsigned char *middle = rt_arena_alloc(&arena, page - 64);
    unsigned char *newest = rt_arena_alloc(&arena, page - 64);
    int ok = oldest && middle && newest;
    for (int i = 0; ok && i < 3; ++i) {
        rt_arena_reset(&arena);
        ok = rt_arena_alloc(&arena, page / 2) == newest &&
             rt_arena_alloc(&arena, page - 64) == middle;
        middle[0] = 42;
        /* Revisit the first block's gap, then advance past the live middle block. */
        ok = ok && rt_arena_alloc(&arena, page / 4) == newest + page / 2 &&
             rt_arena_alloc(&arena, page - 64) == oldest && middle[0] == 42;
    }
    rt_arena_destroy(&arena);
    return check(ok, "arena gap reuse must not rewind a live block");
}

static int name_case(void) {
    char *values[] = {"common/long", "common/", "common/\xff", "common/a", "common/\x80", ""};
    char *names[257];
    const size_t counts[] = {127, 128, 257};
    for (size_t k = 0; k < sizeof(counts) / sizeof(counts[0]); ++k) {
        size_t count = counts[k];
        for (size_t kinds = 5; kinds <= 6; ++kinds) {
            size_t remaining[6] = {0};
            for (size_t i = 0; i < count; ++i) {
                names[i] = values[i % kinds];
                ++remaining[i % kinds];
            }
            rt_sort_strings(names, count);
            for (size_t i = 0; i < count; ++i) {
                size_t j = 0;
                while (j < kinds && names[i] != values[j]) ++j;
                if (j == kinds || !remaining[j] || (i && rt_strcmp(names[i - 1], names[i]) > 0))
                    return check(0, "name sort changed pointers, multiplicity or unsigned byte order");
                --remaining[j];
            }
        }
    }
    return 0;
}

static int memory_case(void) {
    unsigned char a[112], b[112];
    for (size_t n = 0; n <= 80; ++n) {
        for (size_t offset = 0; offset < 8; ++offset) {
            for (size_t i = 0; i < sizeof(a); ++i) a[i] = (unsigned char)i;
            memset(b, 0xff, sizeof(b));
            memcpy(b + 1, a + offset, n);
            if (b[0] != 0xff || b[n + 1] != 0xff || memcmp(a + offset, b + 1, n) ||
                rt_find_byte(b + 1, n, 0xff) != n) return check(0, "unaligned copy and scan boundaries");
            if (n) {
                b[n] = 0xff;
                if (memcmp(a + offset, b + 1, n) >= 0 || rt_find_byte(b + 1, n, 0xff) != n - 1)
                    return check(0, "last byte difference or match");
            }
            memcpy(b, a, sizeof(b));
            memmove(b, b + offset, n);
            if (memcmp(b, a + offset, n) || b[n] != a[n])
                return check(0, "forward overlapping move must read before overwriting the source");
        }
    }
    return 0;
}

int main(void) {
    ToolByteBuffer bytes;
    ToolOutputBuffer output;
    static const char expected[] = "prefix:0,18446744073709551615";
    int failures = 0;

    tool_byte_buffer_init(&bytes);
    failures += check(tool_byte_buffer_append_cstr(&bytes, "prefix:") == 0 &&
                      tool_byte_buffer_append_uint(&bytes, 0ULL) == 0 &&
                      tool_byte_buffer_append_char(&bytes, ',') == 0 &&
                      tool_byte_buffer_append_uint(&bytes, ~0ULL) == 0 &&
                      bytes.size == sizeof(expected) - 1U &&
                      memcmp(bytes.data, expected, bytes.size) == 0,
                      "byte buffer decimal boundaries retain prefix without a terminator");
    tool_byte_buffer_free(&bytes);

    tool_output_buffer_init(&output, -1);
    failures += check(tool_output_buffer_write_cstr(&output, "prefix:") == 0 &&
                      tool_output_buffer_write_uint(&output, 0ULL) == 0 &&
                      tool_output_buffer_write_char(&output, ',') == 0 &&
                      tool_output_buffer_write_uint(&output, ~0ULL) == 0 &&
                      output.length == sizeof(expected) - 1U &&
                      memcmp(output.buffer, expected, output.length) == 0,
                      "stream decimal output stays buffered without touching the fd");
    output.length = sizeof(output.buffer);
    failures += check(tool_output_buffer_write_uint(&output, 1ULL) != 0,
                      "stream decimal flush errors propagate");

    failures += memory_case();
    failures += heap_case();
    failures += literal_case();
    failures += arena_case();
    failures += name_case();
    failures += json_case();
    failures += lzss_case();
    if (failures == 0) rt_write_line(1, "shared tool tests passed");
    return failures != 0;
}
