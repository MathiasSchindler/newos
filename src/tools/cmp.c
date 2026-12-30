#include "tool_cmp.h"

static int parse_skip(const char *s, unsigned long long skip[2]) {
    char left[32];
    size_t n = 0;
    while (s[n] && s[n] != ':') {
        if (n == sizeof(left) - 1U) return -1;
        left[n] = s[n];
        ++n;
    }
    left[n] = 0;
    if (rt_parse_uint(left, &skip[0])) return -1;
    skip[1] = skip[0];
    return s[n] ? rt_parse_uint(s + n + 1, &skip[1]) : 0;
}

int main(int argc, char **argv) {
    ToolCmpOptions options = {.limit = ~0ULL};
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *p = argv[i++];
        if (!rt_strcmp(p, "--")) break;
        while (*++p) {
            if (*p == 's') options.silent = 1;
            else if (*p == 'l') options.list = 1;
            else if (*p == 'i' || *p == 'n') {
                if (!p[1] && i == argc) goto usage;
                const char *arg = p[1] ? p + 1 : argv[i++];
                if (*p == 'i' ? parse_skip(arg, options.skip) : rt_parse_uint(arg, &options.limit)) goto usage;
                break;
            } else goto usage;
        }
    }
    if (argc - i != 2 || (options.silent && options.list)) goto usage;
    return tool_cmp_files(argv + i, &options);
usage:
    tool_write_usage(argv[0], "[-s|-l] [-i SKIP[:SKIP]] [-n LIMIT] file1 file2");
    return 2;
}
