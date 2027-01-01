#include "runtime.h"

int main(int argc, char **argv) {
    static char block[8192];
    size_t used = 0;
    if (argc <= 1) {
        block[used++] = 'y';
        block[used++] = '\n';
    }
    for (int i = 1; i < argc; ++i) {
        size_t n = rt_strlen(argv[i]);
        if (n >= sizeof(block) - used) goto long_line;
        memcpy(block + used, argv[i], n);
        used += n;
        block[used++] = i + 1 == argc ? '\n' : ' ';
    }
    size_t length = sizeof(block) / used * used;
    while (used < length) {
        size_t n = used < length - used ? used : length - used;
        memcpy(block + used, block, n);
        used += n;
    }
    while (!rt_write_all(1, block, length)) {}
    return 0;

long_line:
    for (;;) {
        int i;
        for (i = 1; i < argc; ++i) {
            if (i > 1 && rt_write_char(1, ' ') != 0) {
                return 0;
            }
            if (rt_write_cstr(1, argv[i]) != 0) {
                return 0;
            }
        }
        if (rt_write_char(1, '\n') != 0) {
            return 0;
        }
    }
}
