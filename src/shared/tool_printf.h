#ifndef NEWOS_TOOL_PRINTF_H
#define NEWOS_TOOL_PRINTF_H

#include "math/math.h"
#include "runtime.h"
#include "tool_util.h"
#include <limits.h>

enum { WRITE_ERROR = -1, FORMAT_ERROR = -2, NUMBER_ERROR = -3, STOP = 1 };

static int parse_integer_value(const char *s, int signed_conversion, unsigned long long *value, int *negative) {
    unsigned long long n = 0;
    *negative = 0;
    *value = 0;
    if (!*s) return 0;
    while (tool_ascii_is_space(*s)) ++s;
    if (*s == '\'' || *s == '"') {
        *value = (unsigned char)s[1];
        return 0;
    }
    *negative = *s == '-';
    if (*negative || *s == '+') ++s;
    unsigned int base = *s == '0' ? 8U : 10U;
    if (*s == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16U; s += 2; }
    if (!*s) return -1;
    while (*s) {
        unsigned int d = (unsigned int)tool_hex_value(*s++);
        if (d >= base || n > (ULLONG_MAX - d) / base) return -1;
        n = n * base + d;
    }
    if (signed_conversion && n > (unsigned long long)LLONG_MAX + *negative) return -1;
    *value = n;
    if (!n) *negative = 0;
    return 0;
}

static int real(const char *s, double *value) {
    if (!*s) { *value = 0; return 0; }
    while (tool_ascii_is_space(*s)) ++s;
    const char *body = s + (*s == '-' || *s == '+');
    if (tool_ascii_is_digit(*body) || *body == '.') {
        size_t used, length = rt_strlen(s);
        return tool_decimal_value(s, length, value, &used) || used != length;
    }
    if (tool_str_equal_ignore_case_ascii(body, "inf") || tool_str_equal_ignore_case_ascii(body, "infinity"))
        *value = math_infinity();
    else if (tool_str_equal_ignore_case_ascii(body, "nan")) *value = math_nan();
    else return -1;
    if (*s == '-') *value = math_copy_sign(*value, -1.0);
    return 0;
}

/* Only right-aligned transformed arguments need a sizing pass. */
static int transformed(ToolOutputBuffer *out, const ToolFormat *f, const char *s, size_t *written) {
    int quote = f->spec == 'q';
    size_t limit = f->precision < 0 ? (size_t)-1 : (size_t)f->precision;
    size_t length = 0;
    if (quote && limit) {
        if (out && tool_output_buffer_write_char(out, '\'')) return WRITE_ERROR;
        ++length;
    }
    while (*s) {
        const char *part = s;
        char ch;
        size_t n;
        if (quote && *s == '\'') {
            part = "'\\''";
            ++s;
            n = 4;
        } else if (!quote && *s == '\\') {
            ++s;
            if (*s == 'c') { *written = length; return STOP; }
            int c = tool_format_escape(&s, 1);
            if (c < 0) return FORMAT_ERROR;
            ch = (char)c;
            part = &ch;
            n = 1;
        } else {
            while (*s && *s != (quote ? '\'' : '\\')) ++s;
            n = (size_t)(s - part);
        }
        if (n > limit - length) n = limit - length;
        if (out && tool_output_buffer_write(out, part, n)) return WRITE_ERROR;
        length += n;
    }
    if (quote && length < limit) {
        if (out && tool_output_buffer_write_char(out, '\'')) return WRITE_ERROR;
        ++length;
    }
    *written = length;
    return 0;
}

static int conversion(ToolOutputBuffer *out, const ToolFormat *f, const char *arg) {
    char spec = f->spec;
    if (spec == 's' || spec == 'c') return tool_format_string(out, f, arg, spec == 'c' ? 1U : rt_strlen(arg));
    if (spec == 'b' || spec == 'q') {
        size_t n;
        if (!f->left && f->width) {
            int rc = transformed(0, f, arg, &n);
            if (rc < 0) return rc;
            if ((size_t)f->width > n && tool_format_pad(out, ' ', (size_t)f->width - n)) return WRITE_ERROR;
        }
        int rc = transformed(out, f, arg, &n);
        if (rc) return rc;
        if (f->left && (size_t)f->width > n) return tool_format_pad(out, ' ', (size_t)f->width - n);
        return 0;
    }
    if (tool_contains_char("diuxXo", spec)) {
        unsigned long long n;
        int negative;
        if (parse_integer_value(arg, spec == 'd' || spec == 'i', &n, &negative)) return NUMBER_ERROR;
        return tool_format_integer(out, f, n, negative);
    }
    if (tool_contains_char("fFeEgG", spec)) {
        double value;
        if (real(arg, &value)) return NUMBER_ERROR;
        return tool_format_float(out, f, value);
    }
    return FORMAT_ERROR;
}

static int render(ToolOutputBuffer *out, const char *format, int count, char **args) {
    do {
        int cursor = 0, consumed = 0;
        const char *p = format;
        while (*p) {
            if (*p == '\\') {
                ++p;
                if (*p == 'c') return STOP;
                int ch = tool_format_escape(&p, 0);
                if (ch < 0) return FORMAT_ERROR;
                if (tool_output_buffer_write_char(out, (char)ch)) return WRITE_ERROR;
                continue;
            }
            if (*p != '%') {
                const char *start = p;
                while (*p && *p != '%' && *p != '\\') ++p;
                if (tool_output_buffer_write(out, start, (size_t)(p - start))) return WRITE_ERROR;
                continue;
            }
            if (*++p == '%') {
                ++p;
                if (tool_output_buffer_write_char(out, '%')) return WRITE_ERROR;
                continue;
            }
            int index = -1;
            if (tool_ascii_is_digit(*p)) {
                const char *q = p;
                int pos = tool_format_count(&q);
                if (pos < 0) return FORMAT_ERROR;
                if (*q == '$') {
                    if (!pos) return FORMAT_ERROR;
                    index = pos - 1;
                    p = q + 1;
                }
            }
            ToolFormat field;
            if (tool_format_spec(&p, &field)) return FORMAT_ERROR;
            for (int i = 0; i < 2; ++i) {
                int *item = i ? &field.precision : &field.width;
                if (*item != -2) continue;
                unsigned long long n;
                int negative;
                if (parse_integer_value(cursor < count ? args[cursor++] : "", 1, &n, &negative) || n > INT_MAX)
                    return NUMBER_ERROR;
                if (!i && negative) field.left = 1;
                *item = i && negative ? -1 : (int)n;
            }
            if (index < 0) index = cursor < count ? cursor++ : count;
            if (cursor > consumed) consumed = cursor;
            if (index < count && index >= consumed) consumed = index + 1;
            if (index >= count) consumed = count;
            int rc = conversion(out, &field, index < count ? args[index] : "");
            if (rc) return rc;
        }
        if (!consumed) break;
        count -= consumed;
        args += consumed;
    } while (count);
    return 0;
}

static int tool_printf(int fd, int argc, char **argv) {
    int first = argc > 1 && !rt_strcmp(argv[1], "--") ? 2 : 1;
    if (argc <= first) {
        rt_write_line(2, "Usage: printf [--] FORMAT [ARG ...]");
        return 1;
    }
    ToolOutputBuffer output;
    tool_output_buffer_init(&output, fd);
    int rc = render(&output, argv[first], argc - first - 1, argv + first + 1);
    if (rc != WRITE_ERROR && tool_output_buffer_flush(&output)) rc = WRITE_ERROR;
    if (rc >= 0) return 0;
    rt_write_line(2, rc == WRITE_ERROR ? "printf: write error" :
                     rc == NUMBER_ERROR ? "printf: invalid or out-of-range number" : "printf: invalid format or escape");
    return 1;
}

#endif
