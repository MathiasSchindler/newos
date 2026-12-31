#include "runtime.h"
#include "platform.h"

int rt_write_all(int fd, const void *data, size_t count) {
    const unsigned char *cursor = (const unsigned char *)data;
    size_t written = 0;

    while (written < count) {
        long result = platform_write(fd, cursor + written, count - written);
        if (result <= 0) {
            return -1;
        }
        written += (size_t)result;
    }

    return 0;
}

int rt_write_cstr(int fd, const char *text) {
    return rt_write_all(fd, text, rt_strlen(text));
}

int rt_write_line(int fd, const char *text) {
    char line[256];
    size_t n = rt_strlen(text);
    if (n < sizeof(line)) {
        memcpy(line, text, n);
        line[n] = '\n';
        return rt_write_all(fd, line, n + 1);
    }
    if (rt_write_all(fd, text, n)) return -1;
    return rt_write_char(fd, '\n');
}

int rt_write_char(int fd, char ch) {
    return rt_write_all(fd, &ch, 1);
}

int rt_write_uint(int fd, unsigned long long value) {
    char buffer[32];
    size_t len = rt_unsigned_to_string(value, buffer, sizeof(buffer));
    return rt_write_all(fd, buffer, len);
}

int rt_write_int(int fd, long long value) {
    if (value < 0) {
        char buffer[32];
        buffer[0] = '-';
        size_t n = rt_unsigned_to_string(0ULL - (unsigned long long)value, buffer + 1, sizeof(buffer) - 1U);
        return rt_write_all(fd, buffer, n + 1U);
    }

    return rt_write_uint(fd, (unsigned long long)value);
}
