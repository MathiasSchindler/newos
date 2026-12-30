#include "shell_shared.h"
#include <limits.h>

/* Keep only the most recent star as a retry point, including on long paths. */
int sh_match(const char *pattern, const char *text) {
    const char *star = 0, *retry = 0;
    while (*text) {
        if (*pattern == '*') { star = ++pattern; retry = text; continue; }
        int match = *pattern == '?' || *pattern == *text;
        if (*pattern == '\\' && pattern[1]) match = *++pattern == *text;
        else if (*pattern == '[') {
            const char *p = pattern + 1;
            int invert = *p == '!' || *p == '^', found = 0;
            p += invert;
            while (*p && *p != ']') {
                unsigned char first = (unsigned char)*p++, last = first;
                if (*p == '-' && p[1] && p[1] != ']') { last = (unsigned char)p[1]; p += 2; }
                if (first <= (unsigned char)*text && (unsigned char)*text <= last) found = 1;
            }
            if (*p) { match = found != invert; pattern = p; }
        }
        if (match) { ++pattern; ++text; }
        else if (star) { pattern = star; text = ++retry; }
        else return 0;
    }
    while (*pattern == '*') ++pattern;
    return !*pattern;
}

static int compare_names(const void *a, const void *b) {
    return rt_strcmp(*(char *const *)a, *(char *const *)b);
}

int sh_directory(const char *dir, int hidden, PlatformLightDirEntry **entries, size_t *count) {
    size_t capacity = 128U;
    int directory;
    for (;;) {
        *entries = rt_malloc_array(capacity, sizeof(**entries));
        if (!*entries) return -1;
        int rc = platform_collect_light_entries(dir, hidden, *entries, capacity, count, &directory);
        if (!rc && directory) return 0;
        rt_free(*entries);
        if (rc != PLATFORM_ENTRIES_FULL) return 1;
        if (capacity > (size_t)-1 / 2U) return -1;
        capacity *= 2U;
    }
}

static int glob_arg(ShCommand *cmd, const char *arg) {
    const char *base = tool_base_name(arg);
    size_t prefix = (size_t)(base - arg), count;
    char *dir = prefix ? sh_copy(arg, prefix) : 0;
    if (prefix && !dir) return -1;
    PlatformLightDirEntry *entries;
    int start = cmd->argc, result = sh_directory(dir ? dir : ".", *base == '.', &entries, &count);
    if (!result) {
        for (size_t i = 0; i < count; ++i) {
            const char *name = entries[i].name;
            if (!sh_match(base, name)) continue;
            char path[SH_MAX_LINE];
            if ((dir && tool_join_path(dir, name, path, sizeof(path))) || sh_arg(cmd, dir ? path : name)) {
                result = -1;
                break;
            }
        }
        rt_free(entries);
    }
    rt_free(dir);
    if (result < 0) return -1;
    if (start == cmd->argc) return sh_arg(cmd, arg);
    rt_sort(cmd->argv + start, (size_t)(cmd->argc - start), sizeof(char *), compare_names);
    return 0;
}

typedef struct {
    ShCommand *args;
    ToolByteBuffer field;
    int mode, present, glob, whitespace;
} Fields;

static int flush(Fields *f) {
    if (!f->present) return 0;
    if (tool_byte_buffer_terminate(&f->field)) return -1;
    char *word = (char *)f->field.data;
    int rc = f->glob && rt_strcmp(word, "[") ? glob_arg(f->args, word) : sh_arg(f->args, word);
    f->field.size = 0;
    f->glob = f->present = 0;
    return rc;
}

static int literal(Fields *f, char ch, int quoted) {
    if (ch == '*' || ch == '?' || ch == '[' || ch == '\\') {
        if (quoted && f->mode == SH_PATTERN && tool_byte_buffer_append_char(&f->field, '\\')) return -1;
        if (!quoted && f->mode == SH_FIELDS && ch != '\\') f->glob = 1;
    }
    f->present = 1;
    f->whitespace = 0;
    return tool_byte_buffer_append_char(&f->field, ch);
}

static int insert(Fields *f, const char *value, int quoted) {
    const char *ifs = 0;
    if (!quoted && f->mode == SH_FIELDS) {
        ifs = sh_value("IFS");
        if (!ifs) ifs = " \t\n";
    }
    for (; *value; ++value) {
        if (ifs && tool_contains_char(ifs, *value)) {
            int space = tool_contains_char(" \t\n", *value);
            if (!space && !f->whitespace) f->present = 1;
            if (space && f->present) f->whitespace = 1;
            if (flush(f)) return -1;
            if (!space) f->whitespace = 0;
        } else if (literal(f, *value, quoted)) return -1;
    }
    return 0;
}

static int arithmetic(const char **cursor, unsigned int precedence, unsigned int depth, long long *result) {
    const char *p = *cursor;
    if (depth >= SH_MAX_DEPTH) return -1;
    while (tool_ascii_is_space(*p)) ++p;
    long long left = 0;
    if (*p == '(' || *p == '-' || *p == '+' || *p == '!') {
        char op = *p++;
        if (arithmetic(&p, op == '(' ? 0 : 4, depth + 1U, &left)) return -1;
        if (op == '(' && *p++ != ')') return -1;
        if (op == '-') left = (long long)(0ULL - (unsigned long long)left);
        if (op == '!') left = !left;
    } else if (tool_ascii_is_digit(*p)) {
        unsigned long long n = 0;
        while (tool_ascii_is_digit(*p)) n = n * 10U + (unsigned int)(*p++ - '0');
        left = (long long)n;
    } else {
        if (*p == '$') ++p;
        if (*p == '$') { ++p; left = sh_pid; }
        else {
            if (!sh_is_name_start_char(*p)) return -1;
            const char *start = p++;
            while (sh_is_name_char(*p)) ++p;
            char *name = sh_copy(start, (size_t)(p - start));
            if (!name) return -1;
            const char *v = sh_value(name);
            rt_free(name);
            if (!v && sh_nounset) return -1;
            if (v && *v) {
                int negative = *v == '-';
                unsigned long long n;
                if (rt_parse_uint(v + negative, &n)) return -1;
                left = (long long)(negative ? 0ULL - n : n);
            }
        }
    }
    for (;;) {
        while (tool_ascii_is_space(*p)) ++p;
        char op = *p;
        unsigned int level = op == '*' || op == '/' || op == '%' ? 3U :
                             op == '+' || op == '-' ? 2U : op == '<' || op == '>' ||
                             ((op == '=' || op == '!') && p[1] == '=') ? 1U : 0U;
        if (level <= precedence) break;
        ++p;
        int equal = level == 1U && *p == '=';
        p += equal;
        long long right;
        if (arithmetic(&p, level, depth + 1U, &right)) return -1;
        if ((op == '/' || op == '%') && (!right || (left == LLONG_MIN && right == -1))) return -1;
        switch (op) {
            case '+': left = (long long)((unsigned long long)left + right); break;
            case '-': left = (long long)((unsigned long long)left - right); break;
            case '*': left = (long long)((unsigned long long)left * right); break;
            case '/': left /= right; break;
            case '%': left %= right; break;
            case '>': left = equal ? left >= right : left > right; break;
            case '<': left = equal ? left <= right : left < right; break;
            case '=': left = left == right; break;
            case '!': left = left != right; break;
        }
    }
    *result = left;
    *cursor = p;
    return 0;
}

static int substitute(Fields *f, const char **cursor, int quoted) {
    const char *p = *cursor;
    const char *end = sh_balanced(p, 0);
    if (!end) return -1;
    *cursor = end;
    if (p[1] == '(' && end[-2] == ')') {
        long long n;
        p += 2;
        if (arithmetic(&p, 0, 0, &n) || p != end - 2) return -1;
        char text[24];
        if (n < 0) text[0] = '-';
        rt_unsigned_to_string(n < 0 ? 0ULL - (unsigned long long)n : (unsigned long long)n,
                              text + (n < 0), sizeof(text) - 1U);
        return insert(f, text, quoted);
    }
    char *source = sh_copy(p + 1, (size_t)(end - p - 2));
    if (!source) return -1;
    ToolByteBuffer buf = {0};
    int rc = sh_capture(source, &buf);
    rt_free(source);
    if (!rc) rc = insert(f, (char *)buf.data, quoted);
    tool_byte_buffer_free(&buf);
    return rc;
}

static int positional(Fields *f, int separate, int quoted) {
    const char *ifs = sh_value("IFS");
    char separator = ifs ? *ifs : ' ';
    for (int i = 0; i < sh_positional.argc; ++i) {
        if (i) {
            if (separate && f->mode == SH_FIELDS) {
                if (flush(f)) return -1;
            } else if (separator && literal(f, separator, quoted)) return -1;
        }
        if (quoted) f->present = 1;
        if (insert(f, sh_positional.argv[i], quoted)) return -1;
    }
    return 0;
}

static int parameter(Fields *f, const char **cursor, int quoted) {
    const char *p = *cursor;
    if (*p == '(') return substitute(f, cursor, quoted);
    int braces = *p == '{';
    const char *end = braces ? sh_balanced(p, 0) : 0;
    if (braces && !end) return -1;
    p += braces;
    int length = braces && *p == '#' && sh_is_name_start_char(p[1]);
    p += length;
    char number[32];
    const char *start = p;
    if (sh_is_name_start_char(*p)) while (sh_is_name_char(*p)) ++p;
    else if (tool_ascii_is_digit(*p)) {
        ++p;
        if (braces) while (tool_ascii_is_digit(*p)) ++p;
    } else if (*p && tool_contains_char("?#$!*@", *p)) ++p;
    else return braces ? -1 : literal(f, '$', quoted);
    *cursor = braces ? end : p;
    if (*start == '@' || *start == '*') return positional(f, *start == '@', quoted);
    char *name = sh_copy(start, (size_t)(p - start));
    if (!name) return -1;
    const char *value = number;
    int rc = -1;
    ShCommand operand = {0};
    if (*name == '?' || *name == '#' || *name == '$' || *name == '!') {
        int n = *name == '?' ? shell_last_status : *name == '#' ? sh_positional.argc :
                *name == '$' ? sh_pid : sh_last_pid;
        if (!n && *name == '!') value = 0;
        else rt_unsigned_to_string((unsigned int)n, number, sizeof(number));
    } else if (tool_ascii_is_digit(*name)) {
        unsigned long long i;
        if (rt_parse_uint(name, &i)) goto done;
        value = !i ? sh_zero : i <= (unsigned int)sh_positional.argc ? sh_positional.argv[i - 1U] : 0;
    } else value = sh_value(name);
    if (braces && p != end - 1) {
        int colon = *p == ':';
        p += colon;
        char op = *p++;
        if (!tool_contains_char("-+=#%", op) || p > end - 1) goto done;
        int trim = op == '#' || op == '%';
        int longest = trim && *p == op;
        p += longest;
        int missing = !value || (colon && !*value);
        if (trim || (op == '+' ? !missing : missing)) {
            char *raw = sh_copy(p, (size_t)(end - 1 - p));
            if (!raw) goto done;
            int error = sh_expand(&operand, raw, trim ? SH_PATTERN : SH_SCALAR);
            rt_free(raw);
            if (error) goto done;
            char *word = operand.argv[0];
            if (trim && value) {
                size_t len = rt_strlen(value);
                char *copy = sh_copy(value, len);
                if (!copy) goto done;
                for (size_t k = 0; k <= len; ++k) {
                    size_t i = longest ? len - k : k;
                    char saved = copy[i];
                    if (op == '#') copy[i] = 0;
                    int match = sh_match(word, op == '#' ? copy : copy + len - i);
                    copy[i] = saved;
                    if (match) {
                        if (op == '#') value += i;
                        else { copy[len - i] = 0; value = copy; }
                        break;
                    }
                }
                rc = insert(f, value, quoted);
                rt_free(copy);
                goto done;
            }
            if (!trim) value = word;
            if (op == '=' && sh_assign(name, word, 0)) goto done;
        } else if (op == '+') value = "";
    }
    if (!value && sh_nounset) tool_write_error("sh", "unset parameter: ", name);
    else {
        if (length) {
            rt_unsigned_to_string(value ? rt_strlen(value) : 0U, number, sizeof(number));
            value = number;
        }
        rc = insert(f, value ? value : "", quoted);
    }
done:
    sh_free_args(&operand);
    rt_free(name);
    return rc;
}

int sh_expand(ShCommand *cmd, const char *text, int mode) {
    const char *scan = text;
    while (*scan && !tool_contains_char("\\'\"$*?[", *scan)) ++scan;
    if (!*scan || (text[0] == '[' && !text[1])) return sh_arg(cmd, text);
    Fields f = {0};
    f.args = cmd;
    f.mode = mode;
    f.present = mode != SH_FIELDS;
    int quote = 0, rc = -1;
    const char *p = text;
    while (*p) {
        char c = *p++;
        if (mode != SH_DOCUMENT && c == '"') {
            quote = !quote;
            if (quote && !(mode == SH_FIELDS && !sh_positional.argc &&
                (!rt_strncmp(p, "$@\"", 3U) || !rt_strncmp(p, "${@}\"", 5U)))) f.present = 1;
        } else if (mode != SH_DOCUMENT && !quote && c == '\'') {
            f.present = 1;
            while (*p && *p != '\'') if (literal(&f, *p++, 1)) goto done;
            if (!*p++) goto done;
        } else if (c == '\\' && *p && ((!quote && mode != SH_DOCUMENT) ||
                   tool_contains_char(mode == SH_DOCUMENT ? "\\$`\n" : "\\$`\"\n", *p))) {
            if (*p != '\n' && literal(&f, *p, 1)) goto done;
            ++p;
        } else if (c == '$') {
            if (parameter(&f, &p, quote)) goto done;
        } else if (literal(&f, c, quote)) goto done;
    }
    if (!quote) rc = flush(&f);
done:
    tool_byte_buffer_free(&f.field);
    if (rc && !sh_interactive) {
        shell_should_exit = 1;
        shell_exit_status = 2;
    }
    return rc;
}
