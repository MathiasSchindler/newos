#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "math/math.h"
#include <limits.h>

int tool_format_count(const char **p) {
    int n = 0;
    while (tool_ascii_is_digit(**p)) {
        int d = *(*p)++ - '0';
        if (n > (INT_MAX - d) / 10) return -1;
        n = n * 10 + d;
    }
    return n;
}

int tool_format_spec(const char **p, ToolFormat *f) {
    *f = (ToolFormat){0};
    for (;;) {
        char c = **p;
        if (c == '-') f->left = 1;
        else if (c == '0') f->zero = 1;
        else if (c == '#') f->alternate = 1;
        else if (c == '+') f->sign = '+';
        else if (c == ' ') { if (!f->sign) f->sign = ' '; }
        else break;
        ++*p;
    }
    if (**p == '*') { ++*p; f->width = -2; }
    else if ((f->width = tool_format_count(p)) < 0) return -1;
    f->precision = -1;
    if (**p == '.') {
        ++*p;
        if (**p == '*') { ++*p; f->precision = -2; }
        else if ((f->precision = tool_format_count(p)) < 0) return -1;
    }
    if (!**p) return -1;
    f->spec = *(*p)++;
    return 0;
}

/* The cursor starts after the backslash. %b additionally accepts \0ddd. */
int tool_format_escape(const char **p, int argument) {
    unsigned char c = (unsigned char)**p;
    if (!c) return '\\';
    ++*p;
    switch (c) {
        case 'a': return '\a';
        case 'b': return '\b';
        case 'e': return 27;
        case 'f': return '\f';
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'v': return '\v';
        case 'x': {
            int n = tool_hex_value(**p);
            if (n < 0) return -1;
            ++*p;
            int d = tool_hex_value(**p);
            if (d >= 0) { ++*p; n = n * 16 + d; }
            return n;
        }
        default: break;
    }
    if (c < '0' || c > '7') return c;
    int n = c - '0', remaining = argument && !n ? 3 : 2;
    while (remaining-- && **p >= '0' && **p <= '7') n = n * 8 + (*(*p)++ - '0');
    return n & 255;
}

int tool_format_pad(ToolOutputBuffer *out, char ch, size_t count) {
    while (count) {
        if (out->length == sizeof(out->buffer) && tool_output_buffer_flush(out)) return -1;
        size_t n = sizeof(out->buffer) - out->length;
        if (n > count) n = count;
        rt_memset(out->buffer + out->length, ch, n);
        out->length += n;
        count -= n;
    }
    return 0;
}

int tool_format_string(ToolOutputBuffer *out, const ToolFormat *f, const char *text, size_t len) {
    if (f->spec != 'c' && f->precision >= 0 && len > (size_t)f->precision) len = (size_t)f->precision;
    size_t pad = (size_t)f->width > len ? (size_t)f->width - len : 0;
    if (!f->left && pad && tool_format_pad(out, ' ', pad)) return -1;
    if (tool_output_buffer_write(out, text, len)) return -1;
    return f->left && pad ? tool_format_pad(out, ' ', pad) : 0;
}

static int write_number(ToolOutputBuffer *out, const ToolFormat *f, const char *digits,
                        size_t n, const char *prefix, size_t prefix_len, size_t zeros, int zero_pad) {
    size_t total = n + prefix_len + zeros;
    size_t spaces = (size_t)f->width > total ? (size_t)f->width - total : 0;
    if (!f->left && f->zero && zero_pad) { zeros += spaces; spaces = 0; }
    if ((!f->left && spaces && tool_format_pad(out, ' ', spaces)) ||
        (prefix_len && tool_output_buffer_write(out, prefix, prefix_len)) ||
        (zeros && tool_format_pad(out, '0', zeros)) || tool_output_buffer_write(out, digits, n)) return -1;
    return f->left && spaces ? tool_format_pad(out, ' ', spaces) : 0;
}

int tool_format_integer(ToolOutputBuffer *out, const ToolFormat *f, unsigned long long n, int negative) {
    char storage[24], *end = storage + sizeof(storage), *p = end;
    char sign = negative ? '-' : f->sign;
    const char *prefix = &sign;
    size_t prefix_len = 0;
    char spec = f->spec;
    if (spec == 'd' || spec == 'i') prefix_len = sign != 0;
    else if (negative) n = 0ULL - n;
    if (n || f->precision != 0) {
        if (spec == 'x' || spec == 'X') {
            const char *hex = spec == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            if (f->alternate && n) { prefix = spec == 'x' ? "0x" : "0X"; prefix_len = 2U; }
            do { *--p = hex[n & 15U]; n >>= 4; } while (n);
        } else if (spec == 'o') {
            do { *--p = (char)('0' + (n & 7U)); n >>= 3; } while (n);
        } else {
            do { *--p = (char)('0' + n % 10U); n /= 10U; } while (n);
        }
    }
    size_t length = (size_t)(end - p);
    size_t zeros = f->precision > (int)length ? (size_t)f->precision - length : 0;
    if (spec == 'o' && f->alternate && !zeros && (!length || *p != '0')) zeros = 1;
    return write_number(out, f, p, length, prefix, prefix_len, zeros, f->precision < 0);
}

/* Convert a finite binary64 magnitude exactly before rounding. 53 binary
   digits times at most 5^1074 need fewer than 770 decimal digits. */
static int decimal_mantissa(double value, char *digits, int *exponent) {
    if (!value) { *exponent = 0; digits[0] = '0'; return 1; }
    int power;
    unsigned long long bits = (unsigned long long)(math_frexp(value, &power) * 0x1p53);
    power -= 53;
    while (power < 0 && !(bits & 1U)) { bits >>= 1; ++power; }
    unsigned int blocks[86];
    int count = 0, places = power < 0 ? -power : 0;
    do {
        blocks[count++] = (unsigned int)(bits % 1000000000U);
        bits /= 1000000000U;
    } while (bits);
    while (power) {
        unsigned int factor = 1;
        if (power > 0) {
            int k = power > 29 ? 29 : power;
            factor <<= k;
            power -= k;
        } else {
            while (power && factor <= 200000000U) { factor *= 5; ++power; }
        }
        unsigned long long carry = 0;
        for (int j = 0; j < count; ++j) {
            carry += (unsigned long long)blocks[j] * factor;
            blocks[j] = (unsigned int)(carry % 1000000000U);
            carry /= 1000000000U;
        }
        if (carry) blocks[count++] = (unsigned int)carry;
    }
    int n = 0;
    while (count) {
        unsigned int v = blocks[--count];
        unsigned int place = 100000000U;
        if (!n) while (place > v) place /= 10U;
        while (place) {
            digits[n++] = (char)('0' + v / place);
            v %= place;
            place /= 10U;
        }
    }
    *exponent = n - places - 1;
    return n;
}

static size_t decimal_digits(double value, char spec, int precision, int alternate, char *text) {
    int upper = spec >= 'A' && spec <= 'Z';
    char mode = tool_ascii_tolower(spec);
    if (!math_is_finite(value)) {
        memcpy(text, math_is_nan(value) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf"), 3);
        return 3;
    }
    char digits[770];
    int e, n = decimal_mantissa(value, digits, &e);
    if (mode == 'g' && !precision) precision = 1;
    int keep = mode == 'f' ? e + 1 + precision : precision + (mode == 'e');
    if (keep < n) {
        int up = 0;
        if (keep >= 0) {
            up = digits[keep] > '5';
            if (digits[keep] == '5') {
                up = keep && ((digits[keep - 1] - '0') & 1);
                for (int j = keep + 1; j < n && !up; ++j) up = digits[j] != '0';
            }
        }
        n = keep > 0 ? keep : 0;
        if (up) {
            while (n && digits[n - 1] == '9') --n;
            if (n) ++digits[n - 1];
            else { digits[n++] = '1'; ++e; }
        } else if (!n) { digits[n++] = '0'; e = 0; }
    }
    int scientific = mode == 'e' || (mode == 'g' && (e < -4 || e >= precision));
    int point = scientific ? 1 : e + 1;
    int fraction = mode == 'g' ? precision - point : precision;
    if (mode == 'g' && !alternate) {
        while (n > 1 && digits[n - 1] == '0') --n;
        fraction = n > point ? n - point : 0;
    }
    size_t used = 0;
    if (point <= 0) text[used++] = '0';
    for (int i = 0; i < point; ++i) text[used++] = i < n ? digits[i] : '0';
    if (fraction || alternate) text[used++] = '.';
    for (int i = point; i < point + fraction; ++i) text[used++] = i >= 0 && i < n ? digits[i] : '0';
    if (scientific) {
        text[used++] = upper ? 'E' : 'e';
        text[used++] = e < 0 ? '-' : '+';
        if (e < 0) e = -e;
        if (e >= 100) text[used++] = (char)('0' + e / 100);
        text[used++] = (char)('0' + e / 10 % 10);
        text[used++] = (char)('0' + e % 10);
    }
    return used;
}

size_t tool_format_general(double value, char text[32]) {
    size_t sign = math_sign_bit(value);
    if (sign) *text = '-';
    size_t n = sign + decimal_digits(math_abs(value), 'g', 6, 0, text + sign);
    text[n] = 0;
    return n;
}

int tool_format_float(ToolOutputBuffer *out, const ToolFormat *f, double value) {
    char digits[1344], sign = math_sign_bit(value) ? '-' : f->sign;
    int precision = f->precision < 0 ? 6 : f->precision;
    if (precision > 1024) return -2;
    size_t n = decimal_digits(math_abs(value), f->spec, precision, f->alternate, digits);
    return write_number(out, f, digits, n, &sign, sign != 0, 0, math_is_finite(value));
}

void tool_format_unsigned_base(unsigned long long value, unsigned int base, int uppercase, char *buffer, size_t buffer_size) {
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    char scratch[64];
    size_t length = 0U;
    size_t index;

    if (buffer_size == 0U) {
        return;
    }
    if (base < 2U || base > 16U) {
        buffer[0] = '\0';
        return;
    }
    if (value == 0ULL) {
        if (buffer_size > 1U) {
            buffer[0] = '0';
            buffer[1] = '\0';
        } else {
            buffer[0] = '\0';
        }
        return;
    }
    while (value != 0ULL && length + 1U < sizeof(scratch)) {
        scratch[length++] = digits[value % base];
        value /= base;
    }
    for (index = 0U; index < length && index + 1U < buffer_size; ++index) {
        buffer[index] = scratch[length - 1U - index];
    }
    buffer[index] = '\0';
}

void tool_format_size(unsigned long long value, int human_readable, char *buffer, size_t buffer_size) {
    static const char units[] = { 'B', 'K', 'M', 'G', 'T', 'P' };
    size_t unit_index = 0;
    unsigned long long scaled = value;
    unsigned long long remainder = 0;
    char digits[32];
    size_t length = 0;

    if (buffer_size == 0) {
        return;
    }

    buffer[0] = '\0';
    if (!human_readable) {
        rt_unsigned_to_string(value, buffer, buffer_size);
        return;
    }

    while (scaled >= 1024ULL && unit_index + 1U < sizeof(units)) {
        remainder = scaled % 1024ULL;
        scaled /= 1024ULL;
        unit_index += 1U;
    }

    rt_unsigned_to_string(scaled, digits, sizeof(digits));
    length = tool_buffer_append_cstr(buffer, buffer_size, length, digits);

    if (unit_index > 0U && scaled < 10ULL && remainder != 0ULL) {
        unsigned long long tenths = (remainder * 10ULL) / 1024ULL;
        length = tool_buffer_append_char(buffer, buffer_size, length, '.');
        length = tool_buffer_append_char(buffer, buffer_size, length, (char)('0' + (tenths > 9ULL ? 9ULL : tenths)));
    }

    (void)tool_buffer_append_char(buffer, buffer_size, length, units[unit_index]);
}

void tool_format_block_size(unsigned long long value, int human_readable, unsigned long long block_size, char *buffer, size_t buffer_size) {
    if (human_readable) {
        tool_format_size(value, 1, buffer, buffer_size);
        return;
    }

    if (block_size > 1ULL) {
        unsigned long long scaled = (value == 0ULL) ? 0ULL : ((value + block_size - 1ULL) / block_size);
        rt_unsigned_to_string(scaled, buffer, buffer_size);
        return;
    }

    rt_unsigned_to_string(value, buffer, buffer_size);
}

size_t tool_count_decimal_digits(unsigned long long value) {
    size_t digits = 1U;

    while (value >= 10ULL) {
        value /= 10ULL;
        digits += 1U;
    }

    return digits;
}
