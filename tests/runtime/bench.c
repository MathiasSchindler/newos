#define _POSIX_C_SOURCE 200809L
#include "bench.h"

#ifdef LIBC_BASELINE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#else
#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#define strlen rt_strlen
#define strcmp rt_strcmp
#define strncmp rt_strncmp
#define malloc rt_malloc
#define realloc rt_realloc
#define free rt_free
#define qsort rt_sort
#endif

static Result target_ns;
static const char *prefix;
static int paired = 1;

static Result now(void) {
#ifdef LIBC_BASELINE
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (Result)t.tv_sec * 1000000000ULL + (Result)t.tv_nsec;
#else
    return platform_get_monotonic_time_ns();
#endif
}

int bench_error(const char *where, int line) {
#ifdef LIBC_BASELINE
    fprintf(stderr, "runtimebench: %s:%d failed\n", where, line);
#else
    rt_write_cstr(2, "runtimebench: ");
    rt_write_cstr(2, where);
    rt_write_char(2, ':');
    rt_write_uint(2, (unsigned int)line);
    rt_write_line(2, " failed");
#endif
    return 1;
}

static int emit(const char *name, size_t size, size_t bytes, Result reps, Result elapsed) {
#ifdef LIBC_BASELINE
    return printf("%s,%zu,%zu,%d,%llu,%llu\n", name, size, bytes, paired, reps, elapsed) < 0;
#else
    return rt_write_cstr(1, name) || rt_write_char(1, ',') || rt_write_uint(1, size) ||
           rt_write_char(1, ',') || rt_write_uint(1, bytes) || rt_write_char(1, ',') ||
           rt_write_uint(1, paired) || rt_write_char(1, ',') || rt_write_uint(1, reps) ||
           rt_write_char(1, ',') || rt_write_uint(1, elapsed) || rt_write_char(1, '\n');
#endif
}

/* The volatile call target prevents LTO from hoisting even a pure, repeated
   lookup. Keep the same loop and result check for the empty control. */
static Operation volatile invoke;

int measure(const char *name, size_t size, size_t bytes, Operation op, Result expected) {
    if (strncmp(name, prefix, strlen(prefix))) return 0;
    invoke = op;
    if (invoke(size) != expected) return bench_error(name, __LINE__);
    if (!target_ns) return emit(name, size, bytes, 1, 0);
    Result reps = 1;
    int calibrated = 0;
    for (;;) {
        Result errors = 0;
        Result start = now();
        for (Result i = 0; i < reps; ++i) errors |= invoke(size) ^ expected;
        Result stop = now();
        if (errors || !start || stop < start) return bench_error(name, __LINE__);
        Result elapsed = stop - start;
        if (calibrated) {
            if (!elapsed) return bench_error(name, __LINE__);
            return emit(name, size, bytes, reps, elapsed);
        }
        if (elapsed >= target_ns) {
            calibrated = 1;
            continue;
        }
        if (reps >= (1ULL << 28)) return bench_error(name, __LINE__);
        Result scale = elapsed ? target_ns / elapsed + 1 : 16;
        reps *= scale > 16 ? 16 : scale;
    }
}

static Result control(size_t n) { return n; }

static Result fork_wait(size_t n) {
    (void)n;
    int status;
#ifdef LIBC_BASELINE
    pid_t pid = fork();
    if (!pid) _exit(0);
    return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status);
#else
    int pid = platform_fork_process();
    if (!pid) platform_exit_child(0);
    return pid > 0 && !platform_wait_process(pid, &status) && !status;
#endif
}

static unsigned char *a, *b;
static size_t offset;

static Result copy_bytes(size_t n) { return memcpy(b + offset, a, n) == b + offset; }
static Result copy_pages(size_t n) {
    for (size_t i = 0; i < n; i += 4096) memcpy(b + i, a + i, 4096);
    return b[n - 1];
}
static Result set_bytes(size_t n) { return memset(b + offset, 0xa5, n) == b + offset; }
static Result move_right(size_t n) { return memmove(b + 1, b, n) == b + 1; }
static Result move_left(size_t n) { return memmove(b, b + 1, n) == b; }
static Result compare_bytes(size_t n) {
    int cmp = memcmp(a, b + offset, n);
    return (cmp > 0) - (cmp < 0) + 1;
}
static size_t find_in(const unsigned char *data, size_t n, unsigned char byte) {
#ifdef LIBC_BASELINE
    const unsigned char *p = memchr(data, byte, n);
    return p ? (size_t)(p - data) : n;
#else
    return rt_find_byte(data, n, byte);
#endif
}
static Result find_byte(size_t n) { return find_in(a + offset, n, '!'); }

/* Unlike a single memchr, each hit determines the start of the next scan. */
static Result delimiters(size_t stride) {
    (void)stride;
    size_t pos = 0, count = 0;
    while (pos < 65536U) {
        pos += find_in(a + pos, 65536U - pos, '\n');
        if (pos == 65536U) break;
        ++pos;
        ++count;
    }
    return count;
}
static Result string_length(size_t n) { (void)n; return strlen((const char *)a); }
static Result string_compare(size_t n) {
    (void)n;
    int cmp = strcmp((const char *)a, (const char *)b);
    return (cmp > 0) - (cmp < 0) + 1;
}
static Result prefix_compare(size_t n) {
    return strncmp((const char *)a, (const char *)b, n) == 0;
}

/* One request contains 256 varying fields, mostly small, in a 64 KiB window. */
static size_t lengths[256], starts[256];
static Result mixed_copy(size_t n) {
    for (size_t i = 0; i < n; ++i)
        memcpy(b + starts[i], a + starts[i] + (i & 15U), lengths[i]);
    return b[starts[n - 1]];
}

#ifndef LIBC_BASELINE
static int guarded_scan_checks(void) {
    size_t page = platform_page_size();
    char *base = platform_allocate_pages(3 * page);
    CHECK(base && page >= 1057);
    char *end = base + 2 * page;
    /* Leave the next page unmapped throughout these allocation-free scans. */
    CHECK(!platform_free_pages(end, page));
    char *other = (char *)b + 1;
    for (size_t n = 0; n <= 129; ++n) {
        char *span = end - n;
        memset(span, 0x7f, n);
        memset(other, 0x7f, n + 1);
        CHECK(!memcmp(span, other, n) && !memcmp(other, span, n));
        CHECK(!strncmp(span, other, n) && !strncmp(other, span, n));
        CHECK(rt_find_byte(span, n, 0xff) == n);
        rt_copy_string((char *)a, n + 1, span);
        CHECK(!a[n] && !memcmp(a, other, n));
        if (n) {
            span[n - 1] = (char)0xff;
            CHECK(rt_find_byte(span, n, 0xff) == n - 1);
            CHECK(memcmp(span, other, n) > 0 && strncmp(other, span, n) < 0);
        }

        char *s = span - 1;
        memset(s, 0x7f, n);
        s[n] = other[n] = 0;
        CHECK(strlen(s) == n);
        CHECK(!strcmp(s, other) && !strcmp(other, s));
        CHECK(!strncmp(s, other, n + 32));
        other[n] = 'x';
        other[n + 1] = 0;
        CHECK(strcmp(s, other) < 0 && strcmp(other, s) > 0);
        if (n >= 3) {
            /* The early high byte must win over a later difference of opposite sign. */
            s[1] = (char)0x80;
            s[n - 1] = 1;
            CHECK(strcmp(s, other) > 0 && strcmp(other, s) < 0);
            CHECK(!strncmp(s, other, 1) && strncmp(s, other, n) > 0);
            CHECK(memcmp(other, s, n) < 0);
            CHECK(rt_find_byte(s, n + 1, 0x80) == 1);
        }
    }
    /* Cross a readable page boundary before stopping at the guard. */
    char *s = base + page - 7;
    size_t length = page + 6;
    memset(s, 0x80, length);
    memset(other, 0x80, length);
    s[length] = other[length] = 0;
    CHECK(strlen(s) == length && !strcmp(s, other));
    /* Exercise every lane in a long group, including differently aligned operands. */
    for (size_t i = 64; i < 640; ++i) {
        s[i] = 0;
        s[i + 1] = (char)0xff;
        CHECK(strlen(s) == i && strcmp(s, other) < 0);
        CHECK(!strncmp(other, s, i) && strncmp(other, s, length) > 0);
        CHECK(!memcmp(other, s, i) && memcmp(s, other, length) < 0);
        CHECK(rt_find_byte(s, length, 0xff) == i + 1);
        s[i] = s[i + 1] = (char)0x80;
    }
    for (size_t n = 993; n <= 1057; ++n) {
        char *p = end - n;
        memset(p, 0x7f, n);
        memset(other, 0x7f, n);
        CHECK(!strncmp(p, other, n) && !memcmp(other, p, n));
        CHECK(rt_find_byte(p, n, 0xff) == n);
        CHECK(memcpy(other, p, n) == other);
        p[n - 1] = 0;
        CHECK(strlen(p) == n - 1 && other[n - 1] == 0x7f);
        CHECK(memcpy(p, other, n) == p && p[n - 1] == 0x7f);
    }
    CHECK(!platform_free_pages(base, 2 * page));
    return 0;
}
#endif

static int memory_checks(void) {
#ifndef LIBC_BASELINE
    CHECK(!guarded_scan_checks());
#endif
    const size_t moves[] = {127, 1023, 1024, 1057, 4096, 1048576, 1048577};
    for (size_t j = 0; j < COUNT(moves); ++j) {
        size_t n = moves[j];
        for (size_t i = 0; i < n; ++i) a[i] = b[i] = (unsigned char)(i ^ (i >> 8));
        for (size_t shift = 1; shift <= 32; ++shift) {
            CHECK(memmove(a + shift, a, n) == a + shift);
            CHECK(!memcmp(a, b, shift) && !memcmp(a + shift, b, n));
            CHECK(memmove(a, a + shift, n) == a && !memcmp(a, b, n));
        }
    }
    for (size_t n = 0; n <= 129; ++n) {
        for (offset = 0; offset < 16; ++offset) {
            for (size_t i = 0; i < 160; ++i) a[i] = b[i] = (unsigned char)i;
            CHECK(memmove(b + offset, b, n) == b + offset);
            for (size_t i = 0; i < 160; ++i)
                CHECK(b[i] == (i >= offset && i < offset + n ? i - offset : i));
            CHECK(memmove(b, b + offset, n) == b);
            for (size_t i = 0; i < n; ++i) CHECK(b[i] == i);
            CHECK(set_bytes(n));
            for (size_t i = 0; i < 160; ++i)
                CHECK(b[i] == (i >= offset && i < offset + n ? 0xa5 : i));
            CHECK(copy_bytes(n) && compare_bytes(n) == 1);
            for (size_t i = 0; i < n; ++i) CHECK(b[offset + i] == i);
            if (n) {
                b[offset + n - 1] = 255;
                CHECK(compare_bytes(n) == 0);
                CHECK(memcmp(b + offset, a, n) > 0);
            }
            CHECK(find_byte(n) == (n > 33 - offset ? 33 - offset : n));
            a[n] = b[offset + n] = 0;
            for (size_t j = 0; j < n; ++j) a[j] = b[offset + j] = (unsigned char)(j + 1);
            CHECK(strlen((char *)b + offset) == n && compare_bytes(n) == 1);
            CHECK(!strcmp((char *)a, (char *)b + offset));
            if (n) {
                b[offset + n - 1] = 255;
                CHECK(strcmp((char *)a, (char *)b + offset) < 0);
                CHECK(!strncmp((char *)a, (char *)b + offset, n - 1));
                CHECK(strncmp((char *)a, (char *)b + offset, n) < 0);
            }
        }
    }
    return 0;
}

static int memory_cases(void) {
    static const size_t sizes[] = {0, 1, 7, 8, 15, 16, 31, 32, 64, 127, 256, 4096, 65536, 1048576, 16777216};
    size_t cap = sizes[COUNT(sizes) - 1] + 128;
    unsigned char *src = malloc(cap), *dst = malloc(cap);
    CHECK(src && dst);
    a = src + ((64 - ((uintptr_t)src & 63U)) & 63U);
    b = dst + ((64 - ((uintptr_t)dst & 63U)) & 63U);
    CHECK(!memory_checks());
    memset(a, 'x', cap - 64);
    memset(b, 'y', cap - 64);
    size_t pages = sizes[COUNT(sizes) - 1];
    RUN("copy.pages4K", pages, pages, copy_pages, 'x');
    CHECK(copy_pages(pages) == 'x' && !memcmp(a, b, pages));
    b[pages] = 'x';
    size_t total = 0;
    for (size_t i = 0; i < COUNT(starts); ++i) {
        starts[i] = (i * 251U) % 61440;
        lengths[i] = i % 32 ? 1 + (i * 29U) % 96 : 4096;
        total += lengths[i];
    }
    memset(b, 'y', 65536);
    RUN("copy.mixed", COUNT(starts), total, mixed_copy, 'x');
    CHECK(mixed_copy(COUNT(starts)) == 'x');
    for (size_t i = 0; i < COUNT(starts); ++i)
        CHECK(!memcmp(b + starts[i], a + starts[i] + (i & 15U), lengths[i]));
    memset(b, 'x', 65536);
    for (size_t i = 0; i < COUNT(sizes); ++i) {
        size_t n = sizes[i];
        offset = 0;
        RUN("copy.aligned", n, n, copy_bytes, 1);
        CHECK(!memcmp(a, b, n));
        CHECK(set_bytes(n));
        RUN("fill.aligned", n, n, set_bytes, 1);
        for (size_t j = 0; j < n; ++j) CHECK(b[j] == 0xa5);
        offset = 1;
        CHECK(copy_bytes(n));
        RUN("copy.offset1", n, n, copy_bytes, 1);
        for (size_t j = 0; j < n; ++j) CHECK(b[j + 1] == 'x');
        RUN("compare.offset1", n, n, compare_bytes, 1);
        RUN("scan.miss.offset1", n, n, find_byte, n);
        offset = 0;
        b[0] = 'x';
        RUN("compare.equal", n, n, compare_bytes, 1);
        if (n && (n <= 16 || n >= 256)) {
            b[0] = 'y';
            RUN("compare.first", n, 1, compare_bytes, 0);
            b[0] = 'x';
            b[n - 1] = 'y';
            RUN("compare.last", n, n, compare_bytes, 0);
            b[n - 1] = 'x';
            a[n - 1] = '!';
            RUN("scan.last", n, n, find_byte, n - 1);
            a[n - 1] = 'x';
            a[0] = '!';
            RUN("scan.first", n, 1, find_byte, 0);
            a[0] = 'x';
            RUN("move.left1", n, n, move_left, 1);
            RUN("move.right1", n, n, move_right, 1);
        }
        if (n <= 65536) {
            a[n] = b[n] = 0;
            RUN("strlen", n, n, string_length, n);
            RUN("strcmp.equal", n, n, string_compare, 1);
            RUN("strncmp.equal", n, n, prefix_compare, 1);
            if (n) {
                b[n - 1] = 'y';
                RUN("strcmp.last", n, n, string_compare, 0);
                b[n - 1] = 'x';
                b[0] = 'y';
                RUN("strcmp.first", n, 1, string_compare, 0);
                b[0] = 'x';
            }
            a[n] = b[n] = 'x';
        }
    }
    const size_t strides[] = {8, 80, 4096};
    for (size_t i = 0; i < COUNT(strides); ++i) {
        size_t stride = strides[i];
        memset(a, 'x', 65536);
        for (size_t j = stride; j <= 65536; j += stride) a[j - 1] = '\n';
        RUN("scan.records", stride, 65536, delimiters, 65536 / stride);
    }
    free(src);
    free(dst);
    return 0;
}

static int sink;
static unsigned char payload[65536];

static Result write_direct(size_t size) {
    for (size_t i = 0; i < sizeof(payload); i += size) {
#ifdef LIBC_BASELINE
        if (write(sink, payload + i, size) != (ssize_t)size) return 0;
#else
        if (rt_write_all(sink, payload + i, size)) return 0;
#endif
    }
    return 1;
}

static int write_cases(void) {
#ifdef LIBC_BASELINE
    sink = open("/dev/null", O_WRONLY);
#else
    sink = platform_open_write_mode("/dev/null", 0600, 0);
#endif
    CHECK(sink >= 0);
    memset(payload, 'x', sizeof(payload));
    const size_t chunks[] = {1, 16, 256, 4096, 16384, 65536};
    for (size_t i = 0; i < COUNT(chunks); ++i)
        RUN("write.direct", chunks[i], sizeof(payload), write_direct, 1);
#ifdef LIBC_BASELINE
    CHECK(!close(sink));
#else
    CHECK(!platform_close(sink));
#endif
    return 0;
}

static Result alloc_pair(size_t n) {
    unsigned char *p = malloc(n);
    if (!p) return 0;
    volatile unsigned char *touch = p;
    touch[0] = 1;
    touch[n - 1] = 2;
    free(p);
    return 1;
}

static size_t live;

static Result burst(size_t n) {
    void *slots[64];
    for (size_t i = 0; i < live; ++i) {
        slots[i] = malloc(n);
        if (!slots[i]) {
            while (i) free(slots[--i]);
            return 0;
        }
        *(unsigned char *)slots[i] = (unsigned char)i;
    }
    Result valid = 1;
    for (size_t i = 0; i < live; ++i) {
        size_t j = (i * 37) % live;
        if (*(unsigned char *)slots[j] != j) valid = 0;
        free(slots[j]);
    }
    return valid;
}

static Result grow(size_t n) {
    unsigned char *p = malloc(32);
    if (!p) return 0;
    p[0] = 7;
    for (size_t i = 64; i <= n; i *= 2) {
        unsigned char *next = realloc(p, i);
        if (!next) { free(p); return 0; }
        p = next;
        p[i - 1] = 9;
    }
    Result ok = p[0] == 7 && p[n - 1] == 9;
    free(p);
    return ok;
}

static int allocation_cases(void) {
    static const size_t sizes[] = {1, 16, 17, 64, 65, 256, 2048, 2049, 16384, 1048576, 8388608 - 64, 8388608};
    live = 64;
    for (size_t i = 0; i < COUNT(sizes); ++i) {
        size_t n = sizes[i];
        RUN("alloc.pair", n, 0, alloc_pair, 1);
        if (n == 64 || n == 2048 || n == 2049 || n == 16384) {
            if (n == 2049) {
                live = 31;
                RUN("alloc.burst31", n, 0, burst, 1);
                live = 32;
                RUN("alloc.burst32", n, 0, burst, 1);
                live = 33;
                RUN("alloc.burst33", n, 0, burst, 1);
                live = 64;
            }
            RUN("alloc.burst64", n, 0, burst, 1);
        }
    }
    RUN("alloc.double", 4096, 0, grow, 1);
    RUN("alloc.double", 1048576, 0, grow, 1);
    return 0;
}

static const char *decimal;
static Result number;
static char digits[32];

static Result parse_uint(size_t n) {
    (void)n;
    Result value;
#ifdef LIBC_BASELINE
    char *end;
    errno = 0;
    value = strtoull(decimal, &end, 10);
    if (errno || end == decimal || *end) return 0;
#else
    if (rt_parse_uint(decimal, &value)) return 0;
#endif
    return value == number ? 1 : 2;
}

static Result format_uint(size_t n) {
    (void)n;
#ifdef LIBC_BASELINE
    return (Result)snprintf(digits, sizeof(digits), "%llu", number);
#else
    return rt_unsigned_to_string(number, digits, sizeof(digits));
#endif
}

static Result parse_field(size_t n) {
    double value;
    size_t used;
#ifdef LIBC_BASELINE
    (void)n;
    char *end;
    errno = 0;
    value = strtod(decimal, &end);
    if (errno) return 0;
    used = (size_t)(end - decimal);
#else
    if (tool_decimal_value(decimal, n, &value, &used)) return 0;
#endif
    return value == -1250.0 ? used : 0;
}

static int numeric_cases(void) {
    static const Result values[] = {0, 42, 12345, 4294967295ULL, ~0ULL};
    const char *strings[] = {"0", "42", "12345", "4294967295", "18446744073709551615"};
    for (size_t i = 0; i < COUNT(values); ++i) {
        decimal = strings[i];
        number = values[i];
        size_t n = strlen(decimal);
        RUN("parse.decimal", n, n, parse_uint, 1);
        RUN("format.decimal", n, n, format_uint, n);
        CHECK(format_uint(n) == n && !strcmp(digits, decimal));
#ifndef LIBC_BASELINE
        for (size_t width = 1; width <= n; ++width) {
            digits[width] = '!';
            CHECK(rt_unsigned_to_string(number, digits, width) == width - 1);
            CHECK(!strcmp(digits, decimal + n - width + 1) && digits[width] == '!');
        }
#endif
    }
    decimal = "18446744073709551616";
    RUN("parse.overflow", 20, 20, parse_uint, 0);
    decimal = "18446744073709551620";
    CHECK(!parse_uint(20));
    decimal = "00018446744073709551615";
    number = ~0ULL;
    CHECK(parse_uint(23) == 1);
    decimal = "1844674407370955161x";
    RUN("parse.bad_tail", 20, 20, parse_uint, 0);
    decimal = "-1250";
    RUN("parse.field.integer", 5, 5, parse_field, 5);
    decimal = "-1250.00";
    RUN("parse.field.fixed", 8, 8, parse_field, 8);
    decimal = "-1.25e+3";
    RUN("parse.field.exponent", 8, 8, parse_field, 8);
    decimal = "-1250ms";
    RUN("parse.field.suffix", 7, 5, parse_field, 5);
    return 0;
}

static unsigned int source[4096], sorted[4096];

static int cmp_uint(const void *l, const void *r) {
    unsigned int x = *(const unsigned int *)l, y = *(const unsigned int *)r;
    return (x > y) - (x < y);
}

static Result sort_uint(size_t n) {
    memcpy(sorted, source, n * sizeof(*sorted));
    qsort(sorted, n, sizeof(*sorted), cmp_uint);
    return sorted[n - 1];
}

static int cmp_bytes(const void *a, const void *b) {
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

/* Shell glob expansion sorts pointers, not the strings they refer to. */
static char *names_in[512], *names_out[512];

#ifdef LIBC_BASELINE
static int cmp_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
#endif

static Result sort_names(size_t n) {
    memcpy(names_out, names_in, n * sizeof(*names_in));
#ifdef LIBC_BASELINE
    qsort(names_out, n, sizeof(*names_out), cmp_name);
#else
    rt_sort_strings(names_out, n);
#endif
    return names_out[0] == (const char *)payload;
}

static int name_cases(void) {
    const size_t width = 96;
    CHECK(COUNT(names_in) * width <= sizeof(payload));
    for (size_t n = 32; n <= COUNT(names_in); n *= 16) {
        for (int shared = 0; shared <= 1; ++shared) {
            size_t pos = shared ? width - 3 : 0;
            for (size_t i = 0; i < n; ++i) {
                unsigned char *row = payload + i * width;
                memset(row, 'x', width);
                row[pos] = (unsigned char)('a' + i / 26);
                row[pos + 1] = (unsigned char)('a' + i % 26);
                row[width - 1] = 0;
                names_in[(i * 137) % n] = (char *)row;
            }
            RUN(shared ? "sort.names.shared" : "sort.names.early", n, 0, sort_names, 1);
            CHECK(sort_names(n));
            for (size_t i = 0; i < n; ++i)
                CHECK(names_out[i] == (const char *)payload + i * width);
        }
    }
    return 0;
}

static int sort_cases(void) {
    /* Odd strides, unaligned elements and many ties: move whole records,
       not just the key. */
    unsigned char storage[1 + 97 * 17], seen[97] = {0};
    for (size_t i = 0; i < 97; ++i) {
        unsigned char *row = storage + 1 + i * 17;
        memset(row, (int)i, 17);
        row[0] = (unsigned char)(i % 9);
    }
    qsort(storage + 1, 97, 17, cmp_bytes);
    for (size_t i = 0; i < 97; ++i) {
        const unsigned char *row = storage + 1 + i * 17;
        CHECK(row[1] < 97 && !seen[row[1]] && row[0] == row[1] % 9);
        seen[row[1]] = 1;
        CHECK(!i || row[-17] <= row[0]);
        for (size_t j = 2; j < 17; ++j) CHECK(row[j] == row[1]);
    }
    const char *names[] = {"sort.shuffled", "sort.sorted", "sort.reverse", "sort.ties"};
    for (size_t n = 32; n <= COUNT(source); n *= 128) {
        for (size_t k = 0; k < COUNT(names); ++k) {
            for (size_t i = 0; i < n; ++i)
                source[i] = (unsigned int)(k == 2 ? n - i - 1 : k == 3 ? i % 8 : i);
            if (!k) {
                unsigned int state = 1234567;
                for (size_t i = n; i > 1; --i) {
                    state = state * 1664525U + 1013904223U;
                    size_t j = (state >> 8) % i;
                    unsigned int tmp = source[i - 1];
                    source[i - 1] = source[j];
                    source[j] = tmp;
                }
            }
            RUN(names[k], n, 0, sort_uint, k == 3 ? 7 : n - 1);
            CHECK(sort_uint(n) == (k == 3 ? 7 : n - 1));
            for (size_t i = 0; i < n; ++i) CHECK(sorted[i] == (k == 3 ? i / (n / 8) : i));
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    prefix = argv[2];
    unsigned int ms = 0;
    CHECK(*argv[1]);
    for (const char *s = argv[1]; *s; ++s) {
        CHECK(*s >= '0' && *s <= '9');
        ms = ms * 10 + (unsigned int)(*s - '0');
        CHECK(ms <= 100);
    }
    target_ns = (Result)ms * 1000000ULL;
    RUN("control.call", 1, 0, control, 1);
    RUN("process.fork_wait", 1, 0, fork_wait, 1);
    if (memory_cases() || allocation_cases() || numeric_cases() || sort_cases() || name_cases() || write_cases()) return 1;
#ifdef LIBC_BASELINE
    CHECK(!fflush(stdout));
#else
    paired = 0;
    if (runtime_workloads()) return 1;
#endif
    return 0;
}
