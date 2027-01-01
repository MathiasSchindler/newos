#include "runtime.h"
#include "../../platform/common/string_scan.h"

#include <limits.h>

size_t rt_strlen(const char *text) {
    return platform_string_length(text, (size_t)-1);
}

int rt_strcmp(const char *lhs, const char *rhs) {
    if (!*lhs || *lhs != *rhs) return (unsigned char)*lhs - (unsigned char)*rhs;
    return platform_string_compare(lhs + 1, rhs + 1, (size_t)-1);
}

int rt_strncmp(const char *lhs, const char *rhs, size_t count) {
    return platform_string_compare(lhs, rhs, count);
}

void rt_copy_string(char *dst, size_t dst_size, const char *src) {
    if (!dst_size) return;
    size_t n = platform_string_length(src, dst_size - 1);
    if (n) memmove(dst, src, n);
    dst[n] = '\0';
}

int rt_join_path(const char *dir_path, const char *name, char *buffer, size_t buffer_size) {
    size_t dir_len = rt_strlen(dir_path);
    size_t name_len = rt_strlen(name);
    int need_slash = (dir_len > 0 && dir_path[dir_len - 1] != '/');

    if (dir_len + (size_t)need_slash + name_len + 1 > buffer_size) {
        return -1;
    }

    memcpy(buffer, dir_path, dir_len);
    if (need_slash) {
        buffer[dir_len] = '/';
        memcpy(buffer + dir_len + 1, name, name_len + 1);
    } else {
        memcpy(buffer + dir_len, name, name_len + 1);
    }

    return 0;
}

size_t rt_unsigned_to_string(unsigned long long value, char *buffer, size_t buffer_size) {
    static const char pairs[] =
        "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
        "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";
    if (!buffer_size) return 0;
    char storage[20], *end = storage + sizeof(storage), *p = end;
    while (value >= 100U) {
        unsigned int pair = 2U * (unsigned int)(value % 100U);
        *--p = pairs[pair + 1];
        *--p = pairs[pair];
        value /= 100U;
    }
    unsigned int pair = 2U * (unsigned int)value;
    if (p == end && buffer_size >= 3) {
        size_t leading = value >= 10U;
        buffer[0] = pairs[pair];
        buffer[leading] = pairs[pair + 1];
        buffer[leading + 1] = '\0';
        return leading + 1;
    }
    *--p = pairs[pair + 1];
    if (value >= 10U) *--p = pairs[pair];
    size_t digits = (size_t)(end - p);
    if (digits >= buffer_size) digits = buffer_size - 1U;
    memcpy(buffer, end - digits, digits);
    buffer[digits] = '\0';
    return digits;
}

int rt_is_digit_string(const char *text) {
    size_t i = 0;

    if (text == 0 || text[0] == '\0') {
        return 0;
    }

    while (text[i] != '\0') {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
        i += 1;
    }

    return 1;
}

int rt_parse_pid_value(const char *text) {
    unsigned long long value = 0;

    if (text == 0 || rt_parse_uint(text, &value) != 0 || value > (unsigned long long)INT_MAX) {
        return -1;
    }

    return (int)value;
}

void rt_trim_newline(char *text) {
    size_t len = rt_strlen(text);

    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) {
        text[len - 1] = '\0';
        len -= 1;
    }
}
