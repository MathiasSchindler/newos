#include "runtime.h"

#include <limits.h>

int rt_is_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
}

int rt_parse_uint(const char *text, unsigned long long *value_out) {
    unsigned long long value = 0;
    size_t i = 0;

    if (text == 0 || text[0] == '\0' || value_out == 0) {
        return -1;
    }

    while (text[i] != '\0') {
        unsigned digit = (unsigned)(text[i] - '0');
        if (digit > 9U || value > ULLONG_MAX / 10ULL ||
            (value == ULLONG_MAX / 10ULL && digit > ULLONG_MAX % 10ULL)) {
            return -1;
        }
        value = value * 10ULL + digit;
        i += 1;
    }

    *value_out = value;
    return 0;
}
