#include "math/math.h"
#include "runtime.h"
#include "tool_util.h"

#define STATS_USAGE "[-s|--sample] [-p P[,P...]] [--json] [FILE ...]"

static int parse_number(const char *text, double *out) {
    int negative = *text == '-', decimal = 0, digits = 0, places = 0;
    unsigned long long mantissa = 0;
    if (negative || *text == '+') ++text;
    while (*text) {
        if (*text == '.' && !decimal) {
            decimal = 1;
        } else if (tool_ascii_is_digit(*text)) {
            digits = 1;
            if (mantissa < 100000000000000000ULL) {
                mantissa = mantissa * 10U + (unsigned int)(*text - '0');
            } else {
                ++places;
            }
            places -= decimal;
        } else break;
        ++text;
    }
    if (!digits) return -1;
    if (*text == 'e' || *text == 'E') {
        ++text;
        int minus = *text == '-', exponent = 0;
        if (minus || *text == '+') ++text;
        if (!tool_ascii_is_digit(*text)) return -1;
        while (tool_ascii_is_digit(*text)) {
            if (exponent < 10000) exponent = exponent * 10 + (*text - '0');
            ++text;
        }
        places += minus ? -exponent : exponent;
    }
    if (*text) return -1;
    double value = (double)mantissa;
    if (mantissa && places) {
        if (places > 308 || places < -342) return -1;
        /* Keep each decimal factor exactly representable, even when the
           final result is subnormal or close to the upper range limit. */
        while (places > 22) { value *= 1e16; places -= 16; }
        while (places < -22) { value /= 1e16; places += 16; }
        if (places < 0) value /= math_pow_int(10.0, -places);
        else value *= math_pow_int(10.0, places);
        if (!math_is_finite(value) || !value) return -1;
    }
    *out = negative ? -value : value;
    return 0;
}

static int read_numbers(ToolArray *values, int fd, const char *path) {
    char buffer[16384], token[1025];
    size_t used = 0;
    for (;;) {
        long n = platform_read(fd, buffer, sizeof(buffer));
        if (n < 0) {
            tool_write_error("stats", "read error: ", path);
            return -1;
        }
        if (!n) buffer[0] = ' ';
        for (long i = 0; i < (n ? n : 1); ++i) {
            char ch = buffer[i];
            if (!tool_ascii_is_space(ch)) {
                if (!ch || used == sizeof(token) - 1U) {
                    tool_write_error("stats", "invalid or oversized number in ", path);
                    return -1;
                }
                token[used++] = ch;
            } else if (used) {
                token[used] = '\0';
                double value;
                if (parse_number(token, &value)) {
                    tool_write_error("stats", "invalid or out-of-range number in ", path);
                    return -1;
                }
                double *slot = tool_array_append(values);
                if (!slot) {
                    tool_write_error("stats", "out of memory", 0);
                    return -1;
                }
                *slot = value;
                used = 0;
            }
        }
        if (!n) return 0;
    }
}

static int compare_numbers(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double percentile(const double *x, size_t n, unsigned int p) {
    size_t remainder = (n - 1U) % 100U * p;
    size_t lo = (n - 1U) / 100U * p + remainder / 100U;
    if (!(remainder % 100U)) return x[lo];
    double t = (double)(remainder % 100U) / 100.0;
    double a = x[lo], b = x[lo + 1U];
    if (a < 0 && b > 0) return a * (1.0 - t) + b * t;
    return a + (b - a) * t;
}

static void moments(const double *x, size_t n, int sample, double *mean, double *stddev) {
    /* Scale by an exact power of two before squaring. Center close values
       before summing so rounding the mean doesn't inflate the variance. */
    int exponent;
    math_frexp(math_max(math_abs(x[0]), math_abs(x[n - 1U])), &exponent);
    if (exponent < -1023) exponent = -1023;
    double scale = math_scalbn(1.0, -exponent);
    double origin = x[0] > 0 ? x[0] * scale : x[n - 1U] < 0 ? x[n - 1U] * scale : 0;
    double sum = 0, correction = 0;
    for (size_t i = 0; i < n; ++i) {
        double term = x[i] * scale - origin;
        double next = sum + term;
        correction += math_abs(sum) >= math_abs(term) ? (sum - next) + term : (term - next) + sum;
        sum = next;
    }
    double average = (sum + correction) / (double)n;
    *mean = (origin + average) / scale;
    double squares = 0;
    for (size_t i = 0; i < n; ++i) {
        double delta = (x[i] * scale - origin) - average;
        squares += delta * delta;
    }
    *stddev = math_sqrt(squares / (double)(n - sample)) / scale;
}

static void format_value(char text[40], double value) {
    char digits[20];
    size_t used = 0;
    if (value < 0) text[used++] = '-';
    value = math_abs(value);
    if (value < 0x1p64 && value == (double)(unsigned long long)value) {
        rt_unsigned_to_string((unsigned long long)value, text + used, 40U - used);
        return;
    }
    int exponent = 0;
    if (value >= 1e308) {
        /* Rounding to 15 digits here can turn a finite number into infinity. */
        value /= 1e308;
        exponent = 308;
    }
    while (value >= 1e16) { value /= 1e16; exponent += 16; }
    while (value < 1e-16) { value *= 1e16; exponent -= 16; }
    while (value >= 10) { value /= 10; ++exponent; }
    while (value < 1) { value *= 10; --exponent; }
    unsigned long long scaled = (unsigned long long)(value * (exponent == 308 ? 1e16 : 1e14) + 0.5);
    if (scaled == 1000000000000000ULL) {
        scaled /= 10;
        ++exponent;
    }
    rt_unsigned_to_string(scaled, digits, sizeof(digits));
    size_t count = rt_strlen(digits);
    while (count > 1U && digits[count - 1U] == '0') --count;
    int scientific = exponent < -4 || exponent >= 15;
    int point = scientific ? 1 : exponent + 1;
    for (int i = point <= 0 ? point - 1 : 0; i < point || i < (int)count; ++i) {
        if (i == point) text[used++] = '.';
        text[used++] = i < 0 || i >= (int)count ? '0' : digits[i];
    }
    if (scientific) {
        text[used++] = 'e';
        if (exponent < 0) text[used++] = '-';
        rt_unsigned_to_string((unsigned int)(exponent < 0 ? -exponent : exponent), text + used, 40U - used);
    } else text[used] = '\0';
}

static int write_value(const char *key, double value, int json) {
    char text[40];
    format_value(text, value);
    if (json && rt_write_cstr(1, ",\"")) return -1;
    if (rt_write_cstr(1, key) || rt_write_cstr(1, json ? "\":" : " ")) return -1;
    return json ? rt_write_cstr(1, text) : rt_write_line(1, text);
}

static int report(const double *x, size_t n, int sample, const unsigned char *requested) {
    double mean, stddev;
    moments(x, n, sample, &mean, &stddev);
    if (!math_is_finite(mean) || !math_is_finite(stddev)) {
        tool_write_error("stats", "result out of range", 0);
        return 1;
    }
    int json = tool_json_is_enabled();
    if (json && tool_json_begin_event(1, "stats", "stdout", "summary")) return -1;
    if (rt_write_cstr(1, json ? ",\"data\":{\"count\":" : "count ") || rt_write_uint(1, n)) return -1;
    if (!json && rt_write_char(1, '\n')) return -1;
    if (write_value("min", x[0], json) || write_value("max", x[n - 1U], json) ||
        write_value("mean", mean, json) || write_value("median", percentile(x, n, 50), json)) return -1;
    for (unsigned int i = 0; i <= 100; ++i) {
        if (!requested[i]) continue;
        char key[5] = "p";
        rt_unsigned_to_string(i, key + 1, sizeof(key) - 1U);
        if (write_value(key, percentile(x, n, i), json)) return -1;
    }
    if (write_value("stddev", stddev, json)) return -1;
    if (json && (tool_json_field_bool(1, "sample", sample) || rt_write_char(1, '}') || tool_json_end_event(1))) return -1;
    return 0;
}

int main(int argc, char **argv) {
    ToolOptState opt;
    unsigned char requested[101] = {0};
    int sample = 0, custom = 0, flag;
    tool_opt_init(&opt, argc, argv, "stats", STATS_USAGE);
    while ((flag = tool_opt_next(&opt)) == TOOL_OPT_FLAG) {
        if (!rt_strcmp(opt.flag, "-s") || !rt_strcmp(opt.flag, "--sample")) {
            sample = 1;
            continue;
        }
        const char *p = tool_option_attached_value(opt.flag, "-p", "--percentile");
        if (!p && (!rt_strcmp(opt.flag, "-p") || !rt_strcmp(opt.flag, "--percentile"))) {
            if (tool_opt_require_value(&opt)) return 1;
            p = opt.value;
        }
        if (!p) goto usage;
        for (;;) {
            unsigned int value = 0;
            if (!tool_ascii_is_digit(*p)) goto usage;
            while (tool_ascii_is_digit(*p)) {
                value = value * 10U + (unsigned int)(*p++ - '0');
                if (value > 100U) goto usage;
            }
            requested[value] = 1;
            custom = 1;
            if (!*p) break;
            if (*p++ != ',') goto usage;
        }
    }
    if (flag == TOOL_OPT_HELP) {
        tool_write_usage("stats", STATS_USAGE);
        return 0;
    }
    if (!custom) requested[90] = requested[95] = requested[99] = 1;
    ToolArray values;
    tool_array_init(&values, sizeof(double));
    int status = 1;
    do {
        const char *path = opt.argi < argc ? argv[opt.argi++] : "-";
        int fd, close_input;
        if (tool_open_input(path, &fd, &close_input)) {
            tool_write_error("stats", "cannot open ", path);
            goto done;
        }
        int error = read_numbers(&values, fd, path);
        tool_close_input(fd, close_input);
        if (error) goto done;
    } while (opt.argi < argc);
    if (values.count <= (size_t)sample) {
        tool_write_error("stats", sample ? "sample requires at least two numbers" : "no numbers", 0);
        goto done;
    }
    rt_sort(values.data, values.count, sizeof(double), compare_numbers);
    status = report((const double *)values.data, values.count, sample, requested);
    if (status < 0) {
        tool_write_error("stats", "write error", 0);
        status = 1;
    }
done:
    tool_array_free(&values);
    return status;
usage:
    tool_write_usage("stats", STATS_USAGE);
    return 1;
}
