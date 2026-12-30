#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include <limits.h>

typedef unsigned long long Count;
typedef struct { const char *data; size_t size; } Item;
typedef struct {
    int fd, cycle;
    size_t pos, length;
    unsigned char data[4096];
} Random;

typedef struct { Count key, value; } Swap;
typedef struct {
    Count *dense;
    Swap *sparse;
    size_t mask;
} Range;

static int endpoint(const char **p, long long *result) {
    int negative = **p == '-';
    if (negative || **p == '+') ++*p;
    if (!tool_ascii_is_digit(**p)) return -1;
    Count n = 0, max = (Count)LLONG_MAX + negative;
    do {
        unsigned int digit = (unsigned int)(*(*p)++ - '0');
        if (n > (max - digit) / 10U) return -1;
        n = n * 10U + digit;
    } while (tool_ascii_is_digit(**p));
    *result = negative ? (n == max ? LLONG_MIN : -(long long)n) : (long long)n;
    return 0;
}

static int refill(Random *r) {
    r->pos = 0;
    if (r->cycle) return 0;
    if (r->fd < 0) {
        r->length = sizeof(r->data);
        return platform_random_bytes(r->data, r->length);
    }
    long bytes = platform_read(r->fd, r->data, sizeof(r->data));
    if (bytes == 0 && r->length) {
        /* Preserve the project's repeating-file convention, but never spin
           on an empty file or silently switch to a different source. */
        long long offset = platform_seek(r->fd, 0, PLATFORM_SEEK_CUR);
        if (offset < 0 || platform_seek(r->fd, 0, PLATFORM_SEEK_SET) < 0) return -1;
        if ((Count)offset == r->length) {
            r->cycle = 1;
            return 0;
        }
        bytes = platform_read(r->fd, r->data, sizeof(r->data));
    }
    if (bytes <= 0) return -1;
    r->length = (size_t)bytes;
    return 0;
}

static int choose(Random *r, Count bound, Count *index) {
    if (bound == 1) { *index = 0; return 0; }
    /* Discard the short final bucket. A zero bound denotes all 2^64 values. */
    Count ceiling = bound ? ULLONG_MAX - ((0ULL - bound) % bound) : ULLONG_MAX;
    for (unsigned int attempt = 0; attempt < 128U; ++attempt) {
        Count v = 0;
        for (unsigned int i = 0; i < 8U; ++i) {
            if (r->pos == r->length && refill(r)) return -1;
            v = (v << 8) | r->data[r->pos++];
        }
        if (v <= ceiling) {
            *index = bound ? v % bound : v;
            return 0;
        }
    }
    return -1;
}

static int init_range(Range *range, Count size, Count draws) {
    if (draws <= 1U) return 0;
    if (size && draws >= size / 8U) {
        if (size > (size_t)-1 / sizeof(Count)) return -1;
        range->dense = rt_malloc_array((size_t)size, sizeof(Count));
        if (!range->dense) return -1;
        for (Count i = 0; i < size; ++i) range->dense[i] = i;
    } else {
        size_t capacity = 8;
        while (capacity / 2U < draws) {
            if (capacity > (size_t)-1 / 2U) return -1;
            capacity *= 2U;
        }
        range->sparse = rt_malloc_array(capacity, sizeof(Swap));
        if (!range->sparse) return -1;
        rt_memset(range->sparse, 0, capacity * sizeof(Swap));
        range->mask = capacity - 1U;
    }
    return 0;
}

static Swap *slot(Range *range, Count key) {
    size_t pos = (size_t)(key ^ (key >> 32)) & range->mask;
    while (range->sparse[pos].key && range->sparse[pos].key != key)
        pos = (pos + 1U) & range->mask;
    return &range->sparse[pos];
}

/* Partial Fisher-Yates over a virtual range. Only store displaced values
   when sampling a small fraction of the range. */
static Count take_range(Range *range, Count index, Count last) {
    if (range->dense) {
        Count value = range->dense[index];
        range->dense[index] = range->dense[last];
        return value;
    }
    if (!range->sparse || index == ULLONG_MAX) return index;
    Swap *entry = slot(range, index + 1U);
    Count value = entry->key ? entry->value : index;
    if (index != last) {
        Swap *tail = last == ULLONG_MAX ? 0 : slot(range, last + 1U);
        Count displaced = tail && tail->key ? tail->value : last;
        entry->key = index + 1U;
        entry->value = displaced;
    }
    return value;
}

static int collect(ToolArray *items, const char *data, size_t length, char delimiter) {
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && data[end] != delimiter) ++end;
        Item *item = tool_array_append(items);
        if (!item) return -1;
        *item = (Item){data + start, end - start};
        start = end + 1U;
    }
    return 0;
}

static int same_file(const char *a, const char *b) {
    PlatformDirEntry left, right;
    if (!rt_strcmp(a, b)) return 1;
    return !platform_get_path_info_follow(a, &left) && !platform_get_path_info_follow(b, &right) &&
           left.inode && left.device == right.device && left.inode == right.inode;
}

int main(int argc, char **argv) {
    enum { FILE_INPUT, ARGUMENTS, INTEGERS } mode = FILE_INPUT;
    int i = 1, repeat = 0, limited = 0, result = 1, output_fd = 1;
    char delimiter = '\n';
    const char *output_path = 0, *source = 0;
    long long low = 0, high = 0;
    Count limit = 0, count = 0;
    Range range = {0};
    Random random = {0};
    random.fd = -1;
    ToolArray items;
    unsigned char *input = 0;
    tool_array_init(&items, sizeof(Item));

    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--help")) { result = 0; goto usage; }
        if (!rt_strcmp(arg, "-e") || !rt_strcmp(arg, "--echo")) {
            if (mode != FILE_INPUT) goto usage;
            mode = ARGUMENTS;
        } else if (!rt_strcmp(arg, "-r") || !rt_strcmp(arg, "--repeat")) repeat = 1;
        else if (!rt_strcmp(arg, "-z") || !rt_strcmp(arg, "--zero-terminated")) delimiter = 0;
        else {
            const char *value;
            char flag = arg[1];
            if (flag == '-') {
                if (!rt_strcmp(arg, "--random-source") || tool_starts_with(arg, "--random-source=")) flag = 'R';
                else if (!rt_strcmp(arg, "--output") || tool_starts_with(arg, "--output=")) flag = 'o';
                else if (!rt_strcmp(arg, "--input-range") || tool_starts_with(arg, "--input-range=")) flag = 'i';
                else if (!rt_strcmp(arg, "--head-count") || tool_starts_with(arg, "--head-count=")) flag = 'n';
                else goto usage;
                while (*arg && *arg != '=') ++arg;
                value = *arg ? arg + 1 : i < argc ? argv[i++] : 0;
            } else {
                if (!tool_contains_char("noi", flag)) {
                    if (mode == ARGUMENTS) { --i; break; }
                    goto usage;
                }
                value = arg[2] ? arg + 2 : i < argc ? argv[i++] : 0;
            }
            if (!value || !*value) goto usage;
            if (flag == 'n') {
                if (rt_parse_uint(value, &limit)) goto usage;
                limited = 1;
            } else if (flag == 'o') output_path = value;
            else if (flag == 'R') source = value;
            else if (flag == 'i') {
                if (mode != FILE_INPUT || endpoint(&value, &low) || *value++ != '-' ||
                    endpoint(&value, &high) || *value || high < low) goto usage;
                mode = INTEGERS;
            } else goto usage;
        }
    }
    if (mode == INTEGERS) {
        if (i != argc) goto usage;
        count = (Count)high - (Count)low + 1U;
        if (!count && !limited) {
            tool_write_error("shuf", "full signed range requires -n", 0);
            goto done;
        }
    } else if (mode == ARGUMENTS) {
        while (i < argc) {
            Item *item = tool_array_append(&items);
            if (!item) goto memory;
            *item = (Item){argv[i], rt_strlen(argv[i])};
            ++i;
        }
        count = items.count;
    } else {
        if (argc - i > 1) goto usage;
        if (!limited || limit) {
            size_t size;
            if (tool_read_all_input_report(i < argc ? argv[i] : "-", &input, &size, "shuf")) goto done;
            if (collect(&items, (const char *)input, size, delimiter)) goto memory;
            count = items.count;
        }
    }
    if (!limited || (!repeat && (count || mode != INTEGERS) && limit > count)) limit = count;
    if (repeat && limit && mode != INTEGERS && !count) {
        tool_write_error("shuf", "cannot repeat an empty input", 0);
        goto done;
    }
    if (mode == INTEGERS && !repeat && init_range(&range, count, limit)) goto memory;
    if (source) {
        if (output_path && rt_strcmp(output_path, "-") && same_file(source, output_path)) {
            tool_write_error("shuf", "output is the random source: ", source);
            goto done;
        }
        random.fd = platform_open_read(source);
        if (random.fd < 0) { tool_write_error("shuf", "cannot open random source ", source); goto done; }
    }
    if (limit && count != 1U && refill(&random)) goto random_error;
    if (output_path && rt_strcmp(output_path, "-")) {
        output_fd = platform_open_write(output_path, 0644U);
        if (output_fd < 0) { tool_write_error("shuf", "cannot create ", output_path); goto done; }
    }
    ToolOutputBuffer output;
    tool_output_buffer_init(&output, output_fd);
    for (Count n = 0; n < limit; ++n) {
        Count index;
        if (choose(&random, count, &index)) goto random_error;
        if (mode == INTEGERS) {
            Count offset = repeat ? index : take_range(&range, index, count - 1U);
            Count value = (Count)low + offset;
            if (value > LLONG_MAX) {
                if (tool_output_buffer_write_char(&output, '-')) goto write_error;
                value = 0ULL - value;
            }
            if (tool_output_buffer_write_uint(&output, value)) goto write_error;
        } else {
            Item *list = (Item *)items.data;
            if (tool_output_buffer_write(&output, list[index].data, list[index].size)) goto write_error;
            if (!repeat) list[index] = list[count - 1U];
        }
        if (tool_output_buffer_write_char(&output, delimiter)) goto write_error;
        if (!repeat) --count;
    }
    if (tool_output_buffer_flush(&output)) goto write_error;
    result = 0;
    goto done;
usage:
    tool_write_usage("shuf", "[-r] [-z] [-n COUNT] [-o FILE] [--random-source=FILE] [FILE | -e ARG ... | -i LO-HI]");
    goto done;
memory:
    tool_write_error("shuf", "input or sample too large", 0);
    goto done;
random_error:
    tool_write_error("shuf", "cannot draw from random source", 0);
    goto done;
write_error:
    tool_write_error("shuf", "write error", 0);
done:
    if (random.fd > 2) platform_close(random.fd);
    if (output_fd > 1 && platform_close(output_fd)) { tool_write_error("shuf", "close error", 0); result = 1; }
    rt_free(input);
    rt_free(range.dense);
    rt_free(range.sparse);
    tool_array_free(&items);
    return result;
}
