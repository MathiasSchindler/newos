#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/string_scan.h"

#define TOOL_REGEX_MAX_CAPTURES 32U
#define TOOL_REGEX_MAX_PATTERN_BYTES (64U * 1024U)
#define TOOL_REGEX_MAX_NESTING 64U
#define TOOL_REGEX_MAX_FRAMES 192U
#define TOOL_REGEX_MAX_WORK 8000000ULL

typedef struct {
    const char *starts[TOOL_REGEX_MAX_CAPTURES];
    const char *ends[TOOL_REGEX_MAX_CAPTURES];
    unsigned long long *work_remaining;
    unsigned int frames;
    unsigned int matched;
    int has_branches;
} ToolRegexCaptures;

#define TOOL_REGEX_REPEAT_UNBOUNDED (~0ULL)

static size_t tool_regex_decode_codepoint(const char *text, unsigned int *codepoint_out);
static int tool_regex_codepoints_equal(unsigned int lhs, unsigned int rhs, int ignore_case);

static int tool_regex_is_utf8_continuation(unsigned char ch) {
    return (ch & 0xc0U) == 0x80U;
}

typedef enum { REGEX_LITERAL, REGEX_SIMPLE_DOT, REGEX_GENERAL } ToolRegexKind;

static ToolRegexKind tool_regex_classify(const char *pattern) {
    size_t index = 0U;
    ToolRegexKind kind = REGEX_LITERAL;

    while (pattern[index] != '\0') {
        char ch = pattern[index];
        if (((unsigned char)ch & 0x80U) != 0U ||
            ch == '\\' || ch == '^' || ch == '$' || ch == '*' ||
            ch == '+' || ch == '?' || ch == '{' || ch == '[' || ch == '(' ||
            ch == '|') {
            return REGEX_GENERAL;
        }
        if (ch == '.') kind = REGEX_SIMPLE_DOT;
        index += 1U;
    }
    return kind;
}

static int tool_regex_is_plain_replacement(const char *replacement) {
    size_t index = 0U;

    while (replacement[index] != '\0') {
        if (replacement[index] == '\\' || replacement[index] == '&') return 0;
        index += 1U;
    }
    return 1;
}

static int tool_regex_literal_byte_equal(unsigned char pattern_ch, unsigned char text_ch, int ignore_case) {
    if (ignore_case) {
        if (pattern_ch >= (unsigned char)'A' && pattern_ch <= (unsigned char)'Z') pattern_ch = (unsigned char)(pattern_ch - (unsigned char)'A' + (unsigned char)'a');
        if (text_ch >= (unsigned char)'A' && text_ch <= (unsigned char)'Z') text_ch = (unsigned char)(text_ch - (unsigned char)'A' + (unsigned char)'a');
    }
    return pattern_ch == text_ch;
}

/* Two-Way search: the larger maximal suffix under the two byte orders
   gives a critical split. No per-pattern allocation or skip table. */
static size_t maximal_suffix(const unsigned char *s, size_t n, int reverse, size_t *period) {
    size_t split = 0, candidate = 1, k = 0, p = 1;
    while (candidate + k < n) {
        unsigned char a = s[split + k], b = s[candidate + k];
        if (a == b) {
            if (++k == p) { candidate += p; k = 0; }
        } else if ((a > b) != reverse) {
            candidate += k + 1;
            k = 0;
            p = candidate - split;
        } else {
            split = candidate++;
            k = 0;
            p = 1;
        }
    }
    *period = p;
    return split;
}

static void factor_literal(ToolRegexPattern *p, const char *pattern, size_t n) {
    if (n < 3) return;
    const unsigned char *s = (const unsigned char *)pattern;
    size_t period, other;
    size_t split = maximal_suffix(s, n, 0, &period);
    size_t right = maximal_suffix(s, n, 1, &other);
    if (right > split) { split = right; period = other; }
    p->split = (unsigned int)split;
    if (period <= n - split && !memcmp(s, s + period, split)) {
        p->shift = (unsigned int)period;
        p->retained = (unsigned int)(n - period);
    } else {
        p->shift = (unsigned int)(split > n - split ? split : n - split + 1);
    }
}

int tool_regex_prepare_literal(ToolRegexPattern *p, const char *pattern, size_t n, int ignore_case) {
    if (!p || !pattern || n > TOOL_REGEX_MAX_PATTERN_BYTES) return -1;
    *p = (ToolRegexPattern){.pattern = pattern, .length = n, .literal = 1, .ignore_case = ignore_case};
    if (!ignore_case) factor_literal(p, pattern, n);
    return 0;
}

static const char *literal_find(const ToolRegexPattern *p, const char *needle, size_t n, const char *text) {
    size_t split = p->split, memory = 0, known = 0;
    if (n < 3) {
        for (;;) {
            text += platform_string_span(text, (size_t)-1, (unsigned char)*needle);
            if (!*text) return 0;
            if (n == 1 || text[1] == needle[1]) return text;
            ++text;
        }
    }
    for (;;) {
        /* Check for NUL incrementally, not with strlen on every suffix. */
        while (known < split) if (!text[known++]) return 0;
        if (!memory && text[split] != needle[split]) {
            text += platform_string_span(text + split, (size_t)-1, (unsigned char)needle[split]);
            if (!text[split]) return 0;
        }
        size_t i = memory > split ? memory : split;
        while (i < n && text[i] == needle[i]) ++i;
        if (i < n) {
            if (!text[i]) return 0;
            text += i - split + 1;
            known = split;
            memory = 0;
        } else {
            i = split;
            while (i > memory && text[i - 1] == needle[i - 1]) --i;
            if (i <= memory) return text;
            text += p->shift;
            known = n - p->shift;
            memory = p->retained;
        }
    }
}

static int tool_regex_search_literal(const ToolRegexPattern *prepared,
                                     const char *text,
                                     size_t search_start,
                                     int ignore_case,
                                     size_t *start_out,
                                     size_t *end_out,
                                     ToolRegexCaptures *captures_out) {
    const char *pattern = prepared->pattern;
    size_t pattern_len = prepared->length, pos = search_start;
    unsigned char first;

    if (!pattern_len || !ignore_case) {
        const char *hit = pattern_len ? literal_find(prepared, pattern, pattern_len, text + pos) : text + pos;
        if (!hit) return 0;
        *start_out = (size_t)(hit - text);
        *end_out = *start_out + pattern_len;
        if (captures_out != 0) {
            captures_out->matched = 1U;
            captures_out->starts[0] = hit;
            captures_out->ends[0] = hit + pattern_len;
        }
        return 1;
    }

    first = (unsigned char)pattern[0];
    while (text[pos] != '\0') {
        if (tool_regex_literal_byte_equal(first, (unsigned char)text[pos], ignore_case) ||
            (ignore_case && ((first | (unsigned char)text[pos]) & 0x80U))) {
            size_t index = 0U;
            size_t next = pos;
            while (index < pattern_len && text[next]) {
                unsigned char a = (unsigned char)pattern[index], b = (unsigned char)text[next];
                if (ignore_case && ((a | b) & 0x80U)) {
                    unsigned int lhs, rhs;
                    size_t left = tool_regex_decode_codepoint(pattern + index, &lhs);
                    size_t right = tool_regex_decode_codepoint(text + next, &rhs);
                    if (!tool_regex_codepoints_equal(lhs, rhs, 1)) break;
                    index += left;
                    next += right;
                } else {
                    if (!tool_regex_literal_byte_equal(a, b, ignore_case)) break;
                    ++index;
                    ++next;
                }
            }
            if (index == pattern_len) {
                *start_out = pos;
                *end_out = next;
                if (captures_out != 0) {
                    captures_out->matched = 1U;
                    captures_out->starts[0] = text + pos;
                    captures_out->ends[0] = text + next;
                }
                return 1;
            }
        }
        pos += 1U;
    }
    return 0;
}

static int tool_regex_match_simple_dot_at(const char *pattern, const char *text, size_t text_start, int ignore_case, size_t *end_out) {
    size_t pattern_pos = 0U;
    size_t text_pos = text_start;

    while (pattern[pattern_pos] != '\0') {
        unsigned char pattern_ch = (unsigned char)pattern[pattern_pos];

        if (text[text_pos] == '\0') return 0;
        if (pattern_ch == (unsigned char)'.') {
            size_t advance = ((unsigned char)text[text_pos] < 0x80U) ? 1U : tool_regex_decode_codepoint(text + text_pos, 0);
            text_pos += advance > 0U ? advance : 1U;
        } else {
            if (!tool_regex_literal_byte_equal(pattern_ch, (unsigned char)text[text_pos], ignore_case)) return 0;
            text_pos += 1U;
        }
        pattern_pos += 1U;
    }
    *end_out = text_pos;
    return 1;
}

static int tool_regex_search_simple_dot(const char *pattern,
                                        const char *text,
                                        size_t search_start,
                                        int ignore_case,
                                        size_t *start_out,
                                        size_t *end_out,
                                        ToolRegexCaptures *captures_out) {
    size_t pos = search_start;

    while (text[pos] != '\0') {
        size_t end = 0U;

        if (!ignore_case && *pattern != '.') {
            pos += platform_string_span(text + pos, (size_t)-1, (unsigned char)*pattern);
            if (!text[pos]) return 0;
        }
        if (tool_regex_match_simple_dot_at(pattern, text, pos, ignore_case, &end)) {
            *start_out = pos;
            *end_out = end;
            if (captures_out != 0) {
                captures_out->matched = 1U;
                captures_out->starts[0] = text + pos;
                captures_out->ends[0] = text + end;
            }
            return 1;
        }
        if (tool_regex_is_utf8_continuation((unsigned char)text[pos])) {
            pos += 1U;
        } else {
            size_t advance = tool_regex_decode_codepoint(text + pos, 0);
            pos += advance > 0U ? advance : 1U;
        }
    }
    return 0;
}

static size_t tool_regex_decode_codepoint(const char *text, unsigned int *codepoint_out) {
    size_t index = 0U;
    size_t length;
    unsigned int local_codepoint = 0U;
    unsigned int *target = codepoint_out != 0 ? codepoint_out : &local_codepoint;

    if (text == 0 || text[0] == '\0') {
        if (codepoint_out != 0) {
            *codepoint_out = 0U;
        }
        return 0U;
    }

    if ((unsigned char)text[0] < 0x80U) {
        *target = (unsigned char)text[0];
        return 1U;
    }
    length = 1U;
    while (length < 4U && text[length]) ++length;
    if (rt_utf8_decode(text, length, &index, target) != 0 || index == 0U) {
        if (codepoint_out != 0) {
            *codepoint_out = (unsigned char)text[0];
        }
        return 1U;
    }

    return index;
}

static int tool_regex_codepoints_equal(unsigned int lhs, unsigned int rhs, int ignore_case) {
    if (ignore_case) {
        lhs = rt_unicode_simple_fold(lhs);
        rhs = rt_unicode_simple_fold(rhs);
    }
    return lhs == rhs;
}

static int tool_regex_chars_equal(char lhs, char rhs, int ignore_case) {
    return tool_regex_codepoints_equal((unsigned char)lhs, (unsigned char)rhs, ignore_case);
}

static int tool_regex_is_word_char(unsigned int ch) {
    return rt_unicode_is_word(ch);
}

static int tool_regex_consume_work(ToolRegexCaptures *captures) {
    if (captures->work_remaining == 0 || *captures->work_remaining == 0ULL) return 0;
    *captures->work_remaining -= 1ULL;
    return 1;
}

static int tool_regex_enter(ToolRegexCaptures *captures) {
    if (captures->frames >= TOOL_REGEX_MAX_FRAMES) {
        *captures->work_remaining = 0ULL;
        return 0;
    }
    ++captures->frames;
    return 1;
}

static int tool_regex_nesting_within_limit(const char *pattern) {
    size_t i = 0U;
    unsigned int nesting = 0U;
    int in_class = 0;

    while (pattern[i] != '\0') {
        if (pattern[i] == '\\' && pattern[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (pattern[i] == '[') in_class = 1;
        else if (pattern[i] == ']' && in_class) in_class = 0;
        else if (!in_class && pattern[i] == '(' && ++nesting > TOOL_REGEX_MAX_NESTING) return 0;
        else if (!in_class && pattern[i] == ')' && nesting > 0U) nesting -= 1U;
        i += 1U;
    }
    return 1;
}

static int tool_regex_decode_escape(char code, char *out) {
    if (out == 0) {
        return -1;
    }

    if (code == 'n') {
        *out = '\n';
    } else if (code == 'r') {
        *out = '\r';
    } else if (code == 't') {
        *out = '\t';
    } else if (code == 'f') {
        *out = '\f';
    } else if (code == 'v') {
        *out = '\v';
    } else {
        *out = code;
    }
    return 0;
}

static int tool_regex_escape_matches(char code, unsigned int ch, int ignore_case) {
    char decoded = '\0';

    if (code == 'd') {
        return ch >= '0' && ch <= '9';
    }
    if (code == 'D') {
        return !(ch >= '0' && ch <= '9');
    }
    if (code == 'w') {
        return tool_regex_is_word_char(ch);
    }
    if (code == 'W') {
        return !tool_regex_is_word_char(ch);
    }
    if (code == 's') {
        return rt_unicode_is_space(ch);
    }
    if (code == 'S') {
        return !rt_unicode_is_space(ch);
    }

    (void)tool_regex_decode_escape(code, &decoded);
    return tool_regex_codepoints_equal((unsigned char)decoded, ch, ignore_case);
}

static size_t tool_regex_skip_class(const char *pattern, size_t pos, size_t end) {
    size_t i = pos + 1U;

    if (i < end && pattern[i] == '^') {
        i += 1U;
    }
    if (i < end && pattern[i] == ']') {
        i += 1U;
    }

    while (i < end) {
        if (pattern[i] == '\\' && i + 1U < end) {
            i += 2U;
            continue;
        }
        if (pattern[i] == '[' && i + 1U < end && pattern[i + 1U] == ':') {
            i += 2U;
            while (i + 1U < end && !(pattern[i] == ':' && pattern[i + 1U] == ']')) i += 1U;
            if (i + 1U < end) {
                i += 2U;
                continue;
            }
        }
        if (pattern[i] == ']') {
            return i + 1U;
        }
        i += 1U;
    }

    return pos + 1U;
}

static size_t tool_regex_find_group_end(const char *pattern, size_t pos, size_t end) {
    size_t i = pos + 1U;
    unsigned long long depth = 1ULL;

    while (i < end) {
        if (pattern[i] == '\\' && i + 1U < end) {
            i += 2U;
            continue;
        }
        if (pattern[i] == '[') {
            i = tool_regex_skip_class(pattern, i, end);
            continue;
        }
        if (pattern[i] == '(') {
            depth += 1ULL;
        } else if (pattern[i] == ')') {
            depth -= 1ULL;
            if (depth == 0ULL) {
                return i;
            }
        }
        i += 1U;
    }

    return end;
}

static size_t tool_regex_group_index(const char *pattern, size_t group_pos) {
    size_t i = 0U;
    size_t count = 0U;
    size_t end = group_pos + 1U;

    while (i < end && i <= group_pos) {
        if (pattern[i] == '\\' && i + 1U < end) {
            i += 2U;
            continue;
        }
        if (pattern[i] == '[') {
            i = tool_regex_skip_class(pattern, i, end);
            continue;
        }
        if (pattern[i] == '(') {
            count += 1U;
            if (i == group_pos) {
                return count;
            }
        }
        i += 1U;
    }

    return 0U;
}

static size_t tool_regex_atom_span(const char *pattern, size_t pos, size_t end) {
    if (pos >= end) {
        return 0U;
    }
    if (pattern[pos] == '\\' && pos + 1U < end) {
        size_t length = 2U;
        if (pattern[pos + 1U] >= '0' && pattern[pos + 1U] <= '9' && pos + 2U < end &&
            pattern[pos + 2U] >= '0' && pattern[pos + 2U] <= '9') {
            length += 1U;
        }
        return length;
    }
    if (pattern[pos] == '[') {
        return tool_regex_skip_class(pattern, pos, end) - pos;
    }
    if (pattern[pos] == '(') {
        size_t close = tool_regex_find_group_end(pattern, pos, end);
        if (close < end) {
            return close - pos + 1U;
        }
    }
    if (((unsigned char)pattern[pos] & 0x80U) != 0U) {
        size_t i = pos + 1U;
        while (i < end && tool_regex_is_utf8_continuation((unsigned char)pattern[i])) {
            i += 1U;
        }
        return i - pos;
    }
    return 1U;
}

static int tool_regex_named_class_matches(const char *name, size_t length, unsigned int ch) {
    int ascii = ch <= 0x7fU;
    int alpha = ascii && ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'));
    int digit = ch >= '0' && ch <= '9';
    int space = rt_unicode_is_space(ch);

    if (length == 5U && rt_strncmp(name, "alnum", length) == 0) return alpha || digit;
    if (length == 5U && rt_strncmp(name, "alpha", length) == 0) return alpha;
    if (length == 5U && rt_strncmp(name, "blank", length) == 0) return ch == ' ' || ch == '\t';
    if (length == 5U && rt_strncmp(name, "cntrl", length) == 0) return ascii && (ch < 0x20U || ch == 0x7fU);
    if (length == 5U && rt_strncmp(name, "digit", length) == 0) return digit;
    if (length == 5U && rt_strncmp(name, "graph", length) == 0) return ascii && ch > 0x20U && ch < 0x7fU;
    if (length == 5U && rt_strncmp(name, "lower", length) == 0) return ch >= 'a' && ch <= 'z';
    if (length == 5U && rt_strncmp(name, "print", length) == 0) return ascii && ch >= 0x20U && ch < 0x7fU;
    if (length == 5U && rt_strncmp(name, "punct", length) == 0) return ascii && ch > 0x20U && ch < 0x7fU && !alpha && !digit;
    if (length == 5U && rt_strncmp(name, "space", length) == 0) return space;
    if (length == 5U && rt_strncmp(name, "upper", length) == 0) return ch >= 'A' && ch <= 'Z';
    if (length == 6U && rt_strncmp(name, "xdigit", length) == 0) {
        return digit || (ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f');
    }
    return -1;
}

static int tool_regex_class_matches(const char *pattern, size_t atom_len, unsigned int ch, int ignore_case) {
    size_t i = 1U;
    int negate = 0;
    int matched = 0;
    char compare_ch = (char)(ch <= 0x7fU ? ch : 0);

    if (ignore_case && ch <= 0x7fU) {
        compare_ch = tool_ascii_tolower(compare_ch);
    }

    if (pattern == 0 || atom_len < 2U || pattern[0] != '[') {
        return 0;
    }

    if (pattern[i] == '^') {
        negate = 1;
        i += 1U;
    }

    while (i + 1U < atom_len) {
        int current_is_special = 0;
        char current = '\0';

        if (pattern[i] == '[' && i + 2U < atom_len && pattern[i + 1U] == ':') {
            size_t name_start = i + 2U;
            size_t name_end = name_start;

            while (name_end + 1U < atom_len && !(pattern[name_end] == ':' && pattern[name_end + 1U] == ']')) name_end += 1U;
            if (name_end + 1U < atom_len) {
                int result = tool_regex_named_class_matches(pattern + name_start, name_end - name_start, ch);
                if (result < 0) return -1;
                if (result) matched = 1;
                i = name_end + 2U;
                continue;
            }
        }

        if (pattern[i] == '\\' && i + 2U < atom_len) {
            char code = pattern[i + 1U];
            int special = tool_regex_escape_matches(code, ch, ignore_case);
            if (code == 'd' || code == 'D' || code == 'w' || code == 'W' || code == 's' || code == 'S') {
                if (special) {
                    matched = 1;
                }
                current_is_special = 1;
            } else {
                (void)tool_regex_decode_escape(code, &current);
            }
            i += 2U;
        } else {
            current = pattern[i];
            i += 1U;
        }

        if (current_is_special) {
            continue;
        }

        if (ignore_case) {
            current = tool_ascii_tolower(current);
        }

        if (i + 1U < atom_len && pattern[i] == '-' && pattern[i + 1U] != ']') {
            char range_end = '\0';

            i += 1U;
            if (pattern[i] == '\\' && i + 1U < atom_len) {
                (void)tool_regex_decode_escape(pattern[i + 1U], &range_end);
                i += 2U;
            } else {
                range_end = pattern[i];
                i += 1U;
            }

            if (ignore_case) {
                range_end = tool_ascii_tolower(range_end);
            }

            if (!ignore_case && (unsigned char)current > (unsigned char)range_end) return -1;
            if (current <= compare_ch && compare_ch <= range_end) {
                matched = 1;
            }
        } else if (current == compare_ch) {
            matched = 1;
        }
    }

    return negate ? !matched : matched;
}

/* A group must match the rest of its enclosing sequence before committing
   to a branch or repetition count. */
typedef struct ToolRegexTail {
    size_t pos, end, capture;
    const char *start;
    const struct ToolRegexTail *next;
} ToolRegexTail;

static int tool_regex_match_expression(const char *pattern,
                                       size_t pos,
                                       size_t end,
                                       const char *text,
                                       const char *origin,
                                       int ignore_case,
                                       ToolRegexCaptures *captures,
                                       const ToolRegexTail *tail,
                                       const char **end_out);

static int tool_regex_match_atom(const char *pattern,
                                 size_t pos,
                                 size_t atom_end,
                                 const char *text,
                                 const char *origin,
                                 int ignore_case,
                                 ToolRegexCaptures *captures,
                                 const char **next_text_out) {
    unsigned int text_codepoint = 0U;
    size_t text_advance = 0U;
    if (pos >= atom_end) {
        return 0;
    }

    if (pattern[pos] == '^' && atom_end == pos + 1U) {
        if (text == origin || (text > origin && text[-1] == '\n')) {
            *next_text_out = text;
            return 1;
        }
        return 0;
    }

    if (pattern[pos] == '$' && atom_end == pos + 1U) {
        if (*text == '\0' || *text == '\n') {
            *next_text_out = text;
            return 1;
        }
        return 0;
    }

    if (pattern[pos] == '(' && atom_end > pos + 1U && pattern[atom_end - 1U] == ')') {
        const char *group_end = 0;
        size_t group_index = tool_regex_group_index(pattern, pos);

        if (!tool_regex_match_expression(pattern, pos + 1U, atom_end - 1U, text, origin, ignore_case, captures, 0, &group_end)) {
            return 0;
        }
        if (group_index < TOOL_REGEX_MAX_CAPTURES) {
            captures->matched |= 1U << group_index;
            captures->starts[group_index] = text;
            captures->ends[group_index] = group_end;
        }
        *next_text_out = group_end;
        return 1;
    }

    if (pattern[pos] == '\\' && pos + 1U < atom_end && pattern[pos + 1U] >= '0' && pattern[pos + 1U] <= '9') {
        size_t capture_index = (size_t)(pattern[pos + 1U] - '0');
        if (pos + 2U < atom_end && pattern[pos + 2U] >= '0' && pattern[pos + 2U] <= '9') {
            capture_index = capture_index * 10U + (size_t)(pattern[pos + 2U] - '0');
        }
        if (capture_index >= TOOL_REGEX_MAX_CAPTURES || !(captures->matched & (1U << capture_index))) return 0;
        const char *capture_start = captures->starts[capture_index];
        const char *capture_end = captures->ends[capture_index];
        size_t i = 0U;
        size_t length;

        length = (size_t)(capture_end - capture_start);
        while (i < length) {
            if (text[i] == '\0' || !tool_regex_chars_equal(capture_start[i], text[i], ignore_case)) {
                return 0;
            }
            i += 1U;
        }
        *next_text_out = text + length;
        return 1;
    }

    if (*text == '\0') {
        return 0;
    }

    text_advance = tool_regex_decode_codepoint(text, &text_codepoint);
    if (text_advance == 0U) {
        return 0;
    }

    if (pattern[pos] == '.' && atom_end == pos + 1U && text_codepoint != '\n') {
        *next_text_out = text + text_advance;
        return 1;
    }
    if (pattern[pos] == '[') {
        if (tool_regex_class_matches(pattern + pos, atom_end - pos, text_codepoint, ignore_case) > 0) {
            *next_text_out = text + text_advance;
            return 1;
        }
        return 0;
    }
    if (pattern[pos] == '\\' && pos + 1U < atom_end) {
        if (tool_regex_escape_matches(pattern[pos + 1U], text_codepoint, ignore_case)) {
            *next_text_out = text + text_advance;
            return 1;
        }
        return 0;
    }

    {
        unsigned int pattern_codepoint = 0U;
        size_t pattern_advance = tool_regex_decode_codepoint(pattern + pos, &pattern_codepoint);

        if (pattern_advance > 0U && tool_regex_codepoints_equal(pattern_codepoint, text_codepoint, ignore_case)) {
            *next_text_out = text + text_advance;
            return 1;
        }
    }

    return 0;
}

static int tool_regex_parse_repeat_count(const char *pattern, size_t *pos, size_t end, unsigned long long *value_out) {
    unsigned long long value = 0ULL;
    size_t index = *pos;
    int saw_digit = 0;

    while (index < end && pattern[index] >= '0' && pattern[index] <= '9') {
        saw_digit = 1;
        unsigned int digit = (unsigned int)(pattern[index] - '0');
        if (value > (~0ULL - digit) / 10ULL) return -1;
        value = (value * 10ULL) + digit;
        index += 1U;
    }

    if (!saw_digit) {
        return 0;
    }

    *pos = index;
    *value_out = value;
    return 1;
}

static int tool_regex_parse_quantifier(const char *pattern,
                                       size_t pos,
                                       size_t end,
                                       unsigned long long *min_out,
                                       unsigned long long *max_out,
                                       size_t *quantifier_end_out) {
    if (pos >= end) {
        return 0;
    }

    if (pattern[pos] == '*') {
        *min_out = 0ULL;
        *max_out = TOOL_REGEX_REPEAT_UNBOUNDED;
        *quantifier_end_out = pos + 1U;
        return 1;
    }
    if (pattern[pos] == '+') {
        *min_out = 1ULL;
        *max_out = TOOL_REGEX_REPEAT_UNBOUNDED;
        *quantifier_end_out = pos + 1U;
        return 1;
    }
    if (pattern[pos] == '?') {
        *min_out = 0ULL;
        *max_out = 1ULL;
        *quantifier_end_out = pos + 1U;
        return 1;
    }
    if (pattern[pos] == '{') {
        size_t index = pos + 1U;
        unsigned long long minimum = 0ULL;
        unsigned long long maximum = 0ULL;
        int has_minimum = 0;
        int has_maximum = 0;

        has_minimum = tool_regex_parse_repeat_count(pattern, &index, end, &minimum);
        if (has_minimum <= 0) {
            return 0;
        }

        if (index < end && pattern[index] == '}') {
            *min_out = minimum;
            *max_out = minimum;
            *quantifier_end_out = index + 1U;
            return 1;
        }

        if (index >= end || pattern[index] != ',') {
            return 0;
        }
        index += 1U;

        has_maximum = tool_regex_parse_repeat_count(pattern, &index, end, &maximum);
        if (has_maximum < 0) return 0;
        if (index >= end || pattern[index] != '}') {
            return 0;
        }

        *min_out = minimum;
        *max_out = has_maximum ? maximum : TOOL_REGEX_REPEAT_UNBOUNDED;
        *quantifier_end_out = index + 1U;
        return *max_out == TOOL_REGEX_REPEAT_UNBOUNDED || *max_out >= *min_out;
    }

    return 0;
}

static int tool_regex_match_quantified(const char *pattern,
                                       size_t pos,
                                       size_t atom_end,
                                       size_t rest_pos,
                                       size_t end,
                                       const char *text,
                                       const char *origin,
                                       int ignore_case,
                                       unsigned long long min_count,
                                       unsigned long long max_count,
                                       unsigned long long count,
                                       ToolRegexCaptures *captures,
                                       const ToolRegexTail *tail,
                                       const char **end_out);

static int tool_regex_match_sequence(const char *pattern,
                                     size_t pos,
                                     size_t end,
                                     const char *text,
                                     const char *origin,
                                     int ignore_case,
                                     ToolRegexCaptures *captures,
                                     const ToolRegexTail *tail,
                                     const char **end_out) {
    size_t atom_len;
    size_t atom_end;
    size_t rest_pos;
    unsigned long long min_count = 1ULL;
    unsigned long long max_count = 1ULL;
    size_t quantifier_end = 0U;

next_atom:
    if (!tool_regex_consume_work(captures)) return 0;
    while (pos >= end && tail) {
        if (tail->capture < TOOL_REGEX_MAX_CAPTURES) {
            captures->matched |= 1U << tail->capture;
            captures->starts[tail->capture] = tail->start;
            captures->ends[tail->capture] = text;
        }
        pos = tail->pos;
        end = tail->end;
        tail = tail->next;
    }
    if (pos >= end) {
        *end_out = text;
        return 1;
    }

    atom_len = tool_regex_atom_span(pattern, pos, end);
    if (atom_len == 0U) {
        *end_out = text;
        return 1;
    }

    atom_end = pos + atom_len;
    rest_pos = atom_end;
    if (tool_regex_parse_quantifier(pattern, atom_end, end, &min_count, &max_count, &quantifier_end)) {
        rest_pos = quantifier_end;
        if (!tool_regex_enter(captures)) return 0;
        int matched = tool_regex_match_quantified(pattern, pos, atom_end, rest_pos, end, text, origin,
                                                  ignore_case, min_count, max_count, 0ULL, captures, tail, end_out);
        --captures->frames;
        return matched;
    }

    if (pattern[pos] == '(' && atom_end > pos + 1U && pattern[atom_end - 1U] == ')') {
        ToolRegexTail group = {rest_pos, end, tool_regex_group_index(pattern, pos), text, tail};
        if (!tool_regex_enter(captures)) return 0;
        int matched = tool_regex_match_expression(pattern, pos + 1U, atom_end - 1U, text, origin,
                                                  ignore_case, captures, &group, end_out);
        --captures->frames;
        return matched;
    }
    if (!tool_regex_match_atom(pattern, pos, atom_end, text, origin, ignore_case, captures, &text)) return 0;
    pos = rest_pos;
    goto next_atom;
}

/* Single-codepoint atoms never change captures. Consume them without a stack
   frame per input character, then backtrack over codepoint boundaries. */
static int tool_regex_single_character(const char *pattern, size_t pos) {
    return pattern[pos] != '(' && !(pattern[pos] == '\\' && pattern[pos + 1U] >= '0' && pattern[pos + 1U] <= '9');
}

static const char *tool_regex_repeat(const char *pattern, size_t pos, size_t atom_end,
                                     const char *text, const char *origin, int ignore_case,
                                     unsigned long long max_count, unsigned long long *count,
                                     ToolRegexCaptures *captures) {
    const char *next;
    while (*count < max_count &&
           tool_regex_match_atom(pattern, pos, atom_end, text, origin, ignore_case, captures, &next) &&
           next != text) {
        if (!tool_regex_consume_work(captures)) return 0;
        ++*count;
        text = next;
    }
    return text;
}

static int tool_regex_match_quantified(const char *pattern,
                                       size_t pos,
                                       size_t atom_end,
                                       size_t rest_pos,
                                       size_t end,
                                       const char *text,
                                       const char *origin,
                                       int ignore_case,
                                       unsigned long long min_count,
                                       unsigned long long max_count,
                                       unsigned long long count,
                                       ToolRegexCaptures *captures,
                                       const ToolRegexTail *tail,
                                       const char **end_out) {
    if (!tool_regex_consume_work(captures)) return 0;

    if (tool_regex_single_character(pattern, pos)) {
        const char *cursor = tool_regex_repeat(pattern, pos, atom_end, text, origin, ignore_case,
                                               max_count, &count, captures);
        if (!cursor || count < min_count) return 0;
        for (;;) {
            if (tool_regex_match_sequence(pattern, rest_pos, end, cursor, origin, ignore_case, captures, tail, end_out)) return 1;
            if (count == min_count || cursor == text || !*captures->work_remaining) return 0;
            cursor = text + tool_previous_utf8_codepoint_start(text, (size_t)(cursor - text));
            --count;
        }
    }

    if (max_count == TOOL_REGEX_REPEAT_UNBOUNDED || count < max_count) {
        ToolRegexCaptures local = *captures;
        const char *next = 0;

        if (tool_regex_match_atom(pattern, pos, atom_end, text, origin, ignore_case, &local, &next) &&
            next != text &&
            tool_regex_enter(&local) &&
            tool_regex_match_quantified(pattern,
                                        pos,
                                        atom_end,
                                        rest_pos,
                                        end,
                                        next,
                                        origin,
                                        ignore_case,
                                        min_count,
                                        max_count,
                                        count + 1ULL,
                                        &local,
                                        tail,
                                        end_out)) {
            --local.frames;
            *captures = local;
            return 1;
        }
    }

    if (count >= min_count) {
        return tool_regex_match_sequence(pattern, rest_pos, end, text, origin, ignore_case, captures, tail, end_out);
    }

    return 0;
}

static size_t tool_regex_branch_end(const char *pattern, size_t i, size_t end) {
    unsigned long long depth = 0ULL;

    while (i < end) {
        if (pattern[i] == '\\' && i + 1U < end) {
            i += 2U;
            continue;
        }
        if (pattern[i] == '[') {
            i = tool_regex_skip_class(pattern, i, end);
            continue;
        }
        if (pattern[i] == '(') {
            depth += 1ULL;
            i += 1U;
            continue;
        }
        if (pattern[i] == ')') {
            if (depth > 0ULL) {
                depth -= 1ULL;
            }
            i += 1U;
            continue;
        }
        if (pattern[i] == '|' && depth == 0ULL) break;
        i += 1U;
    }
    return i;
}

static int tool_regex_match_expression(const char *pattern,
                                       size_t pos,
                                       size_t end,
                                       const char *text,
                                       const char *origin,
                                       int ignore_case,
                                       ToolRegexCaptures *captures,
                                       const ToolRegexTail *tail,
                                       const char **end_out) {
    size_t branch_end = captures->has_branches ? tool_regex_branch_end(pattern, pos, end) : end;
    if (branch_end == end) {
        return tool_regex_match_sequence(pattern, pos, end, text, origin, ignore_case, captures, tail, end_out);
    }
    ToolRegexCaptures best;
    const char *longest = 0;
    for (;;) {
        ToolRegexCaptures local = *captures;
        const char *next = 0;
        if (tool_regex_match_sequence(pattern, pos, branch_end, text, origin, ignore_case, &local, tail, &next) &&
            (!longest || next > longest)) {
            best = local;
            longest = next;
        }
        if (branch_end == end || (longest && !*longest)) break;
        pos = branch_end + 1U;
        branch_end = tool_regex_branch_end(pattern, pos, end);
    }
    if (!longest) return 0;
    *captures = best;
    *end_out = longest;
    return 1;
}

static int tool_regex_describe(ToolRegexPattern *prepared, const char *pattern, int ignore_case) {
    if (prepared == 0 || pattern == 0) return -1;
    size_t length = rt_strlen(pattern);
    if (length > TOOL_REGEX_MAX_PATTERN_BYTES) return -1;
    ToolRegexKind kind = tool_regex_classify(pattern);
    if (kind == REGEX_LITERAL)
        return tool_regex_prepare_literal(prepared, pattern, length, ignore_case);
    *prepared = (ToolRegexPattern){.pattern = pattern, .length = length,
        .simple_dot = kind == REGEX_SIMPLE_DOT, .ignore_case = ignore_case,
        .has_branches = tool_contains_char(pattern, '|')};
    if (prepared->has_branches || prepared->simple_dot) return 0;
    prepared->line_start = *pattern == '^' && !tool_contains_char("*+?{", pattern[1]);
    if (ignore_case || prepared->line_start) return 0;

    /* Only consume mandatory, one-byte atoms. A class such as [E] takes
       three pattern bytes but consumes one input byte. */
    size_t pos = 0;
    while (pos < prepared->length && prepared->prefix_length < sizeof(prepared->prefix)) {
        char ch = pattern[pos];
        size_t next = pos + 1U;
        if (ch == '[' && pos + 2U < prepared->length && pattern[pos + 2U] == ']' &&
            !tool_contains_char("\\[]^", pattern[pos + 1U])) {
            ch = pattern[pos + 1U];
            next = pos + 3U;
        } else if (tool_contains_char("\\[](){}^$.*+?|", ch)) break;
        if ((unsigned char)ch >= 128U || tool_contains_char("*+?{", pattern[next])) break;
        prepared->prefix[prepared->prefix_length++] = ch;
        pos = next;
    }
    prepared->prefix_end = (unsigned char)pos;
    factor_literal(prepared, prepared->prefix, prepared->prefix_length);
    return 0;
}

int tool_regex_prepare(ToolRegexPattern *prepared, const char *pattern) {
    if (tool_regex_describe(prepared, pattern, 0) != 0 || !tool_regex_nesting_within_limit(pattern)) return -1;
    return 0;
}

static int tool_regex_match_prepared(const ToolRegexPattern *prepared,
                                      const char *text,
                                      int ignore_case,
                                      size_t search_start,
                                      size_t *start_out,
                                      size_t *end_out,
                                      ToolRegexCaptures *captures_out) {
    size_t pos = search_start;
    const char *pattern = prepared->pattern;
    size_t pattern_end = prepared->length;
    unsigned long long work_remaining = TOOL_REGEX_MAX_WORK;

    if (text == 0 || start_out == 0 || end_out == 0) return -1;
    if (prepared->literal) {
        return tool_regex_search_literal(prepared, text, search_start, ignore_case, start_out, end_out, captures_out);
    }
    if (prepared->simple_dot) {
        return tool_regex_search_simple_dot(pattern, text, search_start, ignore_case, start_out, end_out, captures_out);
    }

    ToolRegexCaptures local;
    ToolRegexCaptures *captures = captures_out ? captures_out : &local;
    size_t prefix = ignore_case ? 0 : prepared->prefix_length;
    while (1) {
        const char *end_ptr = 0;

        if (prefix) {
            const char *hit = literal_find(prepared, prepared->prefix, prefix, text + pos);
            if (!hit) break;
            pos = (size_t)(hit - text);
        }
        /* The mask makes stale capture slots inaccessible on every retry. */
        captures->matched = 0;
        captures->frames = 0;
        captures->has_branches = prepared->has_branches;
        captures->work_remaining = &work_remaining;
        if (tool_regex_match_expression(pattern, prefix ? prepared->prefix_end : 0U, pattern_end,
                                        text + pos + prefix, text, ignore_case, captures, 0, &end_ptr)) {
            *start_out = pos;
            *end_out = (size_t)(end_ptr - text);
            if (captures_out) {
                captures->matched |= 1U;
                captures->starts[0] = text + pos;
                captures->ends[0] = end_ptr;
            }
            return 1;
        }

        if (work_remaining == 0ULL) return -1;
        if (prepared->line_start) {
            pos += platform_string_span(text + pos, (size_t)-1, '\n');
            if (!text[pos]) break;
            ++pos;
            continue;
        }
        if (text[pos] == '\0') {
            break;
        }
        if (tool_regex_is_utf8_continuation((unsigned char)text[pos])) {
            pos += 1U;
        } else {
            size_t advance = tool_regex_decode_codepoint(text + pos, 0);
            pos += advance > 0U ? advance : 1U;
        }
    }

    return 0;
}

int tool_regex_search_prepared(const ToolRegexPattern *prepared, const char *text, size_t search_start,
                               size_t *start_out, size_t *end_out) {
    if (prepared == 0 || prepared->pattern == 0) return -1;
    return tool_regex_match_prepared(prepared, text, prepared->ignore_case, search_start, start_out, end_out, 0);
}

static int tool_regex_search_internal(const char *pattern, const char *text, int ignore_case,
                                      size_t search_start, size_t *start_out, size_t *end_out,
                                      ToolRegexCaptures *captures_out) {
    ToolRegexPattern prepared;
    if (tool_regex_prepare(&prepared, pattern) != 0) return 0;
    return tool_regex_match_prepared(&prepared, text, ignore_case, search_start, start_out, end_out, captures_out) > 0;
}

static int tool_regex_normalize_bre(const char *pattern, ToolByteBuffer *normalized) {
    size_t i = 0U;
    size_t length = rt_strlen(pattern);
    unsigned int nesting = 0U;

    while (pattern[i] != '\0') {
        char ch = pattern[i];

        if (ch == '[') {
            size_t next = tool_regex_skip_class(pattern, i, length);
            if (tool_byte_buffer_append(normalized, pattern + i, next - i) != 0) return -1;
            i = next;
            continue;
        }
        if (ch == '\\' && pattern[i + 1U] != '\0') {
            char escaped = pattern[i + 1U];
            if (escaped == '(' || escaped == ')' || escaped == '|' || escaped == '+' || escaped == '?' || escaped == '{' || escaped == '}') {
                if (escaped == '(' && ++nesting > TOOL_REGEX_MAX_NESTING) return -1;
                if (escaped == ')' && nesting > 0U) nesting -= 1U;
                if (tool_byte_buffer_append_char(normalized, escaped) != 0) return -1;
            } else {
                if (tool_byte_buffer_append(normalized, pattern + i, 2U) != 0) return -1;
            }
            i += 2U;
            continue;
        }
        if (ch == '(' || ch == ')' || ch == '|' || ch == '+' || ch == '?' || ch == '{' || ch == '}' ||
            (ch == '*' && (i == 0U || (i == 1U && pattern[0] == '^')))) {
            if (tool_byte_buffer_append_char(normalized, '\\') != 0) return -1;
        }
        if (tool_byte_buffer_append_char(normalized, ch) != 0) return -1;
        i += 1U;
    }
    return tool_byte_buffer_terminate(normalized);
}

int tool_regex_prepare_bre(ToolRegexPattern *prepared, const char *pattern, ToolByteBuffer *normalized) {
    if (!prepared || !pattern || !normalized) return -1;
    normalized->size = 0;
    if (tool_regex_normalize_bre(pattern, normalized)) return -1;
    return tool_regex_prepare(prepared, (const char *)normalized->data);
}

int tool_regex_prepare_ex(ToolRegexPattern *prepared, const char *pattern, int ignore_case,
                          int extended, ToolByteBuffer *normalized) {
    size_t depth = 0U;
    int can_repeat = 0;
    if (!pattern || !prepared || rt_strlen(pattern) > TOOL_REGEX_MAX_PATTERN_BYTES) return -1;
    if (!extended) {
        if (!normalized) return -1;
        normalized->size = 0U;
        if (tool_regex_normalize_bre(pattern, normalized) != 0) return -1;
        pattern = (const char *)normalized->data;
    }
    if (tool_regex_describe(prepared, pattern, ignore_case) != 0) return -1;
    for (size_t i = 0; i < prepared->length; ++i) {
        char ch = pattern[i];
        if (ch == '\\') {
            if (++i == prepared->length) return -1;
        } else if (ch == '[') {
            size_t next = tool_regex_skip_class(pattern, i, prepared->length);
            if (next == i + 1U || tool_regex_class_matches(pattern + i, next - i, 0U, 0) < 0) return -1;
            i = next - 1U;
        } else if (ch == '(') {
            if (++depth > TOOL_REGEX_MAX_NESTING) return -1;
            can_repeat = 0;
            continue;
        } else if (ch == ')') {
            if (!depth) return -1;
            --depth;
        } else if (ch == '|' || ch == '^' || ch == '$') {
            can_repeat = 0;
            continue;
        } else if (ch == '*' || ch == '+' || ch == '?' ||
                   (ch == '{' && pattern[i + 1U] >= '0' && pattern[i + 1U] <= '9')) {
            unsigned long long min, max;
            size_t next;
            if (!can_repeat || !tool_regex_parse_quantifier(pattern, i, prepared->length, &min, &max, &next)) return -1;
            i = next - 1U;
            can_repeat = 0;
            continue;
        }
        can_repeat = 1;
    }
    return depth ? -1 : 0;
}

int tool_regex_search(const char *pattern, const char *text, int ignore_case, size_t search_start, size_t *start_out, size_t *end_out) {
    return tool_regex_search_internal(pattern, text, ignore_case, search_start, start_out, end_out, 0);
}

int tool_regex_search_ex(const char *pattern,
                         const char *text,
                         int ignore_case,
                         int extended,
                         size_t search_start,
                         size_t *start_out,
                         size_t *end_out) {
    ToolByteBuffer normalized;
    int result;

    if (extended) return tool_regex_search_internal(pattern, text, ignore_case, search_start, start_out, end_out, 0);
    tool_byte_buffer_init(&normalized);
    if (tool_regex_normalize_bre(pattern, &normalized) != 0) {
        tool_byte_buffer_free(&normalized);
        return 0;
    }
    result = tool_regex_search_internal((const char *)normalized.data, text, ignore_case, search_start, start_out, end_out, 0);
    tool_byte_buffer_free(&normalized);
    return result;
}

static int tool_regex_append_text(char *buffer, size_t buffer_size, size_t *used, const char *text, size_t length) {
    if (*used >= buffer_size || length >= buffer_size - *used) {
        return -1;
    }
    if (length > 0U) {
        memcpy(buffer + *used, text, length);
        *used += length;
    }
    buffer[*used] = '\0';
    return 0;
}

static int tool_regex_append_replacement(char *buffer,
                                         size_t buffer_size,
                                         size_t *used,
                                         const char *replacement,
                                         const ToolRegexCaptures *captures) {
    size_t i = 0U;

    while (replacement[i] != '\0') {
        if (replacement[i] == '&') {
            if (tool_regex_append_text(buffer, buffer_size, used, captures->starts[0],
                                       (size_t)(captures->ends[0] - captures->starts[0])) != 0) {
                return -1;
            }
            i += 1U;
            continue;
        }

        if (replacement[i] == '\\' && replacement[i + 1U] != '\0') {
            char code = replacement[i + 1U];
            char decoded = '\0';

            if (code >= '0' && code <= '9') {
                size_t capture_index = (size_t)(code - '0');
                size_t consumed = 2U;
                if (replacement[i + 2U] >= '0' && replacement[i + 2U] <= '9') {
                    capture_index = capture_index * 10U + (size_t)(replacement[i + 2U] - '0');
                    consumed += 1U;
                }
                if (capture_index < TOOL_REGEX_MAX_CAPTURES &&
                    (captures->matched & (1U << capture_index)) &&
                    tool_regex_append_text(buffer,
                                           buffer_size,
                                           used,
                                           captures->starts[capture_index],
                                           (size_t)(captures->ends[capture_index] - captures->starts[capture_index])) != 0) {
                    return -1;
                }
                i += consumed;
                continue;
            } else {
                (void)tool_regex_decode_escape(code, &decoded);
                if (tool_regex_append_text(buffer, buffer_size, used, &decoded, 1U) != 0) {
                    return -1;
                }
            }
            i += 2U;
            continue;
        }

        size_t start = i++;
        while (replacement[i] && replacement[i] != '\\' && replacement[i] != '&') ++i;
        if (tool_regex_append_text(buffer, buffer_size, used, replacement + start, i - start) != 0) {
            return -1;
        }
    }

    return 0;
}

int tool_regex_replace_prepared(const ToolRegexPattern *pattern, const char *replacement, const char *input,
                                int global, char *output, size_t output_size, int *changed_out, size_t *length_out) {
    size_t in_pos = 0U;
    size_t out_pos = 0U;
    int changed = 0;
    int after_nonempty = 0;

    if (pattern == 0 || replacement == 0 || input == 0 || output == 0 || output_size == 0U) {
        return -1;
    }

    if (changed_out != 0) {
        *changed_out = 0;
    }

    if (pattern->length == 0U) {
        output[0] = '\0';
        if (tool_regex_append_text(output, output_size, &out_pos, input, rt_strlen(input))) return TOOL_REGEX_OUTPUT_FULL;
        if (length_out) *length_out = out_pos;
        return 0;
    }
    int plain = tool_regex_is_plain_replacement(replacement);
    size_t literal_length = plain ? rt_strlen(replacement) : 0;
    int literal = !pattern->ignore_case && pattern->literal && plain;

    output[0] = '\0';
    while (1) {
        size_t match_start = 0U;
        size_t match_end = 0U;
        ToolRegexCaptures captures;

        if (literal) {
            const char *hit = literal_find(pattern, pattern->pattern, pattern->length, input + in_pos);
            if (!hit) break;
            match_start = (size_t)(hit - input);
            match_end = match_start + pattern->length;
        } else {
            int found = tool_regex_match_prepared(pattern, input, pattern->ignore_case, in_pos,
                                                  &match_start, &match_end, plain ? 0 : &captures);
            if (found < 0) return -1;
            if (!found) break;
        }

        if (!(after_nonempty && match_start == in_pos && match_end == match_start)) {
            if (tool_regex_append_text(output, output_size, &out_pos, input + in_pos, match_start - in_pos) ||
                (plain ? tool_regex_append_text(output, output_size, &out_pos, replacement, literal_length) :
                         tool_regex_append_replacement(output, output_size, &out_pos, replacement, &captures)))
                return TOOL_REGEX_OUTPUT_FULL;
            changed = 1;
        }
        after_nonempty = match_end != match_start;
        in_pos = match_end;
        if (!global || !input[in_pos]) break;
        if (match_end == match_start) {
            size_t advance = tool_regex_decode_codepoint(input + in_pos, 0);
            if (!advance) advance = 1U;
            if (tool_regex_append_text(output, output_size, &out_pos, input + in_pos, advance))
                return TOOL_REGEX_OUTPUT_FULL;
            in_pos += advance;
        }
    }

    if (tool_regex_append_text(output, output_size, &out_pos, input + in_pos, rt_strlen(input + in_pos)) != 0) {
        return TOOL_REGEX_OUTPUT_FULL;
    }

    if (changed_out != 0) {
        *changed_out = changed;
    }
    if (length_out) *length_out = out_pos;
    return 0;
}

int tool_regex_replace(const char *pattern, const char *replacement, const char *input, int ignore_case,
                       int global, char *output, size_t output_size, int *changed_out) {
    ToolRegexPattern prepared;
    if (tool_regex_prepare(&prepared, pattern)) return -1;
    prepared.ignore_case = ignore_case;
    return tool_regex_replace_prepared(&prepared, replacement, input, global, output, output_size, changed_out, 0) ? -1 : 0;
}

int tool_regex_replace_ex(const char *pattern,
                          const char *replacement,
                          const char *input,
                          int ignore_case,
                          int extended,
                          int global,
                          char *output,
                          size_t output_size,
                          int *changed_out) {
    if (extended) return tool_regex_replace(pattern, replacement, input, ignore_case, global, output, output_size, changed_out);
    ToolByteBuffer normalized = {0};
    ToolRegexPattern prepared;
    int result = tool_regex_prepare_bre(&prepared, pattern, &normalized);
    if (!result) {
        prepared.ignore_case = ignore_case;
        result = tool_regex_replace_prepared(&prepared, replacement, input, global, output, output_size, changed_out, 0);
    }
    tool_byte_buffer_free(&normalized);
    return result ? -1 : 0;
}

int tool_wildcard_match(const char *pattern, const char *text) {
    /* A later star can absorb anything an earlier star could retry. */
    const char *star = 0, *retry = 0;
    while (*text) {
        if (*pattern == '*') {
            do ++pattern; while (*pattern == '*');
            if (!*pattern) return 1;
            star = pattern;
            retry = text;
        } else if (*pattern == '?' || *pattern == *text) {
            ++pattern;
            ++text;
        } else if (star) {
            pattern = star;
            text = ++retry;
        } else return 0;
    }
    while (*pattern == '*') ++pattern;
    return !*pattern;
}
