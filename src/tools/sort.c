#include "concurrency.h"
#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#include <limits.h>

#define SORT_RUN_BYTES (24U * 1024U * 1024U)
#define SORT_MERGE_FAN_IN 8U
#define SORT_IO_BUFFER_SIZE 8192U
#define SORT_STORAGE_RESERVE (4U * 1024U * 1024U)
#define SORT_TEMP_PATH_CAPACITY 256U
#define SORT_DEFAULT_MAX_WORKERS 8U
#define SORT_PARALLEL_MIN_LINES 8192U
#define SORT_SEEN_BITS 12U
#define SORT_SEEN_SLOTS (1U << SORT_SEEN_BITS)

typedef enum {
    SORT_TEXT, SORT_NUMERIC, SORT_HUMAN, SORT_MONTH, SORT_VERSION
} SortMode;

typedef struct {
    unsigned long long start, end;
} SortField;

typedef struct {
    int check_only;
    int quiet_check;
    int ignore_case;
    int ignore_leading_blanks;
    int dictionary_order;
    int ignore_nonprinting;
    int normalize;
    SortMode mode;
    int reverse;
    int stable;
    int unique;
    int merge_mode;
    char separator;
    const char *output_path;
    ToolArray fields;
    size_t key_count;
} SortOptions;

typedef struct {
    const char *text;
    size_t length;
    long long rank;
} SortKey;

typedef struct {
    union {
        const char *text;
        size_t offset;
    };
    size_t length;
    unsigned long long prefix;
    SortKey *keys;
} SortLine;

typedef struct {
    SortLine line;
    ToolByteBuffer storage;
    RtArena keys;
} SortRecord;

typedef struct {
    int fd;
    int should_close;
    const char *path;
    char buffer[SORT_IO_BUFFER_SIZE];
    size_t pos, length;
    SortRecord current;
} SortInput;

typedef struct {
    ToolArray lines;
    ToolByteBuffer storage;
    RtArena keys;
    SortLine **order;
    size_t capacity;
    size_t row_cost, byte_cost;
    unsigned long long *seen;
    const SortOptions *active;
    RtTaskPool pool;
    unsigned int workers;
    int initialized;
} SortCollection;

typedef struct {
    char path[SORT_TEMP_PATH_CAPACITY];
} SortRun;

static int error(const char *message, const char *path) {
    rt_write_cstr(2, "sort: ");
    rt_write_cstr(2, message);
    rt_write_line(2, path ? path : "");
    return 2;
}

static int memory_error(void) {
    return error("input too large for available memory", 0);
}

static int write_error(void) {
    return error("write error", 0);
}

static int write_usage(int fd) {
    return rt_write_line(fd, "Usage: sort [-bCcdfiMmnrsuV] [--normalize] [--human-numeric-sort] [-o FILE] [-t CHAR] [-k FIELD[,FIELD]]... [file ...]");
}

static int parse_field(const char **cursor, unsigned long long *field) {
    unsigned long long value = 0ULL;
    while (**cursor >= '0' && **cursor <= '9') {
        unsigned int digit = (unsigned int)(*(*cursor)++ - '0');
        if (value > (ULLONG_MAX - digit) / 10ULL) return -1;
        value = value * 10ULL + digit;
    }
    *field = value;
    return value ? 0 : -1;
}

static int parse_key_spec(const char *text, SortOptions *options) {
    SortField field;
    if (parse_field(&text, &field.start) != 0) return -1;
    field.end = ULLONG_MAX;
    if (*text == ',') {
        ++text;
        if (parse_field(&text, &field.end) != 0 || field.end < field.start) return -1;
    }
    if (*text) return -1;
    /* All fields share the same modifiers; a repeated comparison cannot break a tie. */
    if (options->fields.count) {
        const SortField *last = (const SortField *)options->fields.data + options->fields.count - 1U;
        if (field.start == last->start && field.end == last->end) return 0;
    }
    SortField *slot = tool_array_append(&options->fields);
    if (!slot) return memory_error();
    *slot = field;
    return 0;
}

static int blank(char ch) {
    return ch == ' ' || ch == '\t';
}

static int digit(char ch) {
    return ch >= '0' && ch <= '9';
}

typedef struct {
    unsigned long long number;
    size_t pos;
} FieldCursor;

static SortKey extract_key(const SortLine *line, const SortField *field, const SortOptions *options,
                           FieldCursor *cursor) {
    size_t start = 0U, end = line->length;
    const char *text = line->text;
    if (field) {
        unsigned long long number = cursor->number;
        size_t pos = cursor->pos;
        if (number > field->start) {
            number = 1;
            pos = 0;
        }
        start = end;
        for (;;) {
            if (!options->separator) {
                while (pos < end && blank(text[pos])) ++pos;
            }
            if (number == field->start) start = pos;
            if (options->separator) {
                while (pos < end && text[pos] != options->separator) ++pos;
            } else {
                while (pos < end && !blank(text[pos])) ++pos;
            }
            if (pos == end || number == field->end) {
                cursor->number = number + 1U;
                cursor->pos = pos + (pos < end);
                end = pos;
                break;
            }
            ++number;
            ++pos;
        }
    }
    if (options->ignore_leading_blanks || options->mode == SORT_NUMERIC ||
        options->mode == SORT_HUMAN || options->mode == SORT_MONTH) {
        while (start < end && blank(text[start])) ++start;
    }
    SortKey key = {text + start, end - start, 0};
    return key;
}

static unsigned int suffix_scale(char ch) {
    static const char suffixes[] = "kmgtpe";
    char folded = tool_ascii_tolower(ch);
    for (unsigned int i = 0; suffixes[i]; ++i) {
        if (folded == suffixes[i]) return i + 1U;
    }
    return 0U;
}

/* Keep decimal digits exact. Rank encodes sign and integer digit count;
   for equal ranks, trimmed digit strings compare in magnitude order. */
static int prepare_number(SortKey *key, int human, RtArena *arena) {
    const char *text = key->text;
    size_t length = key->length;
    int negative = length && text[0] == '-';
    size_t i = negative || (length && text[0] == '+');
    while (i < length && text[i] == '0') ++i;
    size_t start = i;
    while (i < length && digit(text[i])) ++i;
    size_t whole = i - start;
    size_t fraction = 0U;
    if (i < length && text[i] == '.') {
        size_t point = i++;
        while (i < length && digit(text[i])) ++i;
        fraction = i - point - 1U;
        while (fraction && text[point + fraction] == '0') --fraction;
    }
    unsigned int scale = human && i < length ? suffix_scale(text[i]) : 0U;
    key->text = text + start;
    key->length = whole;
    if (!whole && !fraction) return 0;
    if (fraction || scale) {
        /* 1024^6 fits in 19 decimal digits; digit * factor + carry fits in 64 bits. */
        size_t padding = scale ? 19U : 0U;
        if (whole + fraction > (size_t)-1 - padding) return -1;
        char *digits = rt_arena_alloc(arena, padding + whole + fraction);
        if (!digits) return -1;
        digits += padding;
        memcpy(digits, text + start, whole);
        if (fraction) memcpy(digits + whole, text + start + whole + 1U, fraction);
        if (scale) {
            unsigned long long factor = 1ULL << (10U * scale);
            unsigned long long carry = 0ULL;
            for (size_t j = whole + fraction; j; --j) {
                carry += (unsigned int)(digits[j - 1U] - '0') * factor;
                digits[j - 1U] = (char)('0' + carry % 10ULL);
                carry /= 10ULL;
            }
            while (carry) {
                *--digits = (char)('0' + carry % 10ULL);
                carry /= 10ULL;
                ++whole;
            }
            while (fraction && digits[whole + fraction - 1U] == '0') --fraction;
        }
        key->text = digits;
        key->length = whole + fraction;
    }
    key->rank = (long long)whole + 1LL;
    if (negative) key->rank = -key->rank;
    return 0;
}

static int month_number(const SortKey *key) {
    static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    if (key->length < 3U) return 0;
    char name[3];
    for (size_t i = 0; i < 3U; ++i) name[i] = tool_ascii_tolower(key->text[i]);
    for (int i = 0; i < 12; ++i) {
        if (memcmp(name, months + i * 3, 3U) == 0) return i + 1;
    }
    return 0;
}

static int prepare_text(SortKey *key, const SortOptions *options, RtArena *arena) {
    if (options->dictionary_order || options->ignore_nonprinting || (options->ignore_case && !options->normalize)) {
        char *filtered = rt_arena_alloc(arena, key->length);
        if (!filtered && key->length) return -1;
        size_t used = 0U;
        for (size_t i = 0; i < key->length; ++i) {
            unsigned char ch = (unsigned char)key->text[i];
            if (options->ignore_nonprinting && (ch < 0x20U || ch >= 0x7fU)) continue;
            if (options->dictionary_order && !blank((char)ch) && !digit((char)ch) &&
                !(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z')) continue;
            filtered[used++] = options->ignore_case ? tool_ascii_tolower((char)ch) : (char)ch;
        }
        key->text = used ? filtered : "";
        key->length = used;
    }
    if (options->normalize && key->length) {
        /* Hangul decomposition and replacement of invalid bytes expand at most 3:1. */
        char *normalized = rt_arena_alloc_array(arena, key->length, 3U);
        if (!normalized || rt_unicode_normalized_key(key->text, key->length, options->ignore_case,
                                                      normalized, key->length * 3U, &key->length) != 0) return -1;
        key->text = normalized;
    }
    return 0;
}

/* Fold the first bytes into an order-preserving prefix. Compare the full
   keys on a collision, including zero-padded strings of different lengths. */
static unsigned long long text_prefix(const char *text, size_t length) {
    if (length >= 8U) return tool_read_u64_be((const unsigned char *)text);
    unsigned long long prefix = 0ULL;
    for (size_t i = 0; i < length; ++i) prefix = (prefix << 8U) | (unsigned char)text[i];
    return length ? prefix << ((8U - length) * 8U) : 0ULL;
}

static unsigned long long key_prefix(const SortKey *key, SortMode mode) {
    if (mode == SORT_TEXT || mode == SORT_VERSION) return text_prefix(key->text, key->length);
    /* Use the high byte for signed magnitude rank and the remaining bytes
       for digits. Outlying ranks still compare exactly on the slow path. */
    if (key->rank < -127) return 0ULL;
    if (key->rank > 126) return ULLONG_MAX;
    unsigned long long digits = text_prefix(key->text, key->length);
    if (key->rank < 0) digits = ~digits;
    return ((unsigned long long)(key->rank + 128) << 56U) | (digits >> 8U);
}

static char *version_length(char *dest, size_t n) {
    if (n < 255U) {
        *dest++ = (char)n;
    } else {
        *dest++ = (char)255;
        for (size_t i = sizeof(n); i; --i) *dest++ = (char)(n >> ((i - 1U) * 8U));
    }
    return dest;
}

/* Encode runs once, in comparison order: significant length, digits, then
   leading zeros. The marker '0' preserves ordering against non-digits. */
static int prepare_version(SortKey *key, RtArena *arena) {
    if (!key->length) return 0;
    char *data = rt_arena_alloc_array(arena, key->length, 4U);
    if (!data) return -1;
    char *out = data;
    size_t i = 0U;
    while (i < key->length) {
        if (!digit(key->text[i])) {
            *out++ = key->text[i++];
            continue;
        }
        size_t begin = i;
        while (i < key->length && key->text[i] == '0') ++i;
        size_t first = i;
        while (i < key->length && digit(key->text[i])) ++i;
        *out++ = '0';
        out = version_length(out, i - first);
        memcpy(out, key->text + first, i - first);
        out = version_length(out + (i - first), first - begin);
    }
    key->text = data;
    key->length = (size_t)(out - data);
    return 0;
}

static int prepare_line(SortLine *line, const SortOptions *options, RtArena *arena, SortKey *keys) {
    line->keys = keys ? keys : rt_arena_alloc_array(arena, options->key_count, sizeof(SortKey));
    if (!line->keys) return -1;
    FieldCursor cursor = {1, 0};
    const SortField *fields = (const SortField *)options->fields.data;
    for (size_t i = 0; i < options->key_count; ++i) {
        SortKey *key = &line->keys[i];
        *key = extract_key(line, fields ? fields + i : 0, options, &cursor);
        if (options->mode == SORT_NUMERIC || options->mode == SORT_HUMAN) {
            if (prepare_number(key, options->mode == SORT_HUMAN, arena) != 0) return -1;
        } else if (options->mode == SORT_MONTH) {
            key->rank = month_number(key);
            key->length = 0U;
        } else {
            if (prepare_text(key, options, arena) != 0) return -1;
            if (options->mode == SORT_VERSION && prepare_version(key, arena) != 0) return -1;
        }
    }
    line->prefix = key_prefix(line->keys, options->mode);
    /* Cache another seven bytes in the unused, nonnegative text rank. */
    if ((options->mode == SORT_VERSION || options->mode == SORT_TEXT) && line->keys[0].length > 8U) {
        line->keys[0].rank = (long long)(text_prefix(line->keys[0].text + 8U, line->keys[0].length - 8U) >> 8U);
    }
    return 0;
}

static int compare_bytes(const char *left, size_t left_len, const char *right, size_t right_len) {
    size_t length = left_len < right_len ? left_len : right_len;
    int result = memcmp(left, right, length);
    if (result) return result < 0 ? -1 : 1;
    return (left_len > right_len) - (left_len < right_len);
}

static int numeric_tiebreak(const SortOptions *options) {
    return options->mode == SORT_NUMERIC && !options->stable && !options->unique;
}

static int compare_lines(const SortLine *a, const SortLine *b, const SortOptions *options) {
    if (options->reverse) {
        const SortLine *tmp = a;
        a = b;
        b = tmp;
    }
    if (a->prefix != b->prefix) return a->prefix < b->prefix ? -1 : 1;
    if (!options->key_count && options->mode == SORT_TEXT)
        return compare_bytes(a->text, a->length, b->text, b->length);
    for (size_t i = 0; i < options->key_count; ++i) {
        const SortKey *left = &a->keys[i], *right = &b->keys[i];
        if (left->rank != right->rank) return left->rank < right->rank ? -1 : 1;
        size_t skip = 0;
        if (!i && options->mode == SORT_NUMERIC && left->length <= 7U && right->length <= 7U) continue;
        if (!i && (options->mode == SORT_TEXT || options->mode == SORT_VERSION)) {
            if (left->length <= 15U || right->length <= 15U) {
                if (left->length != right->length) return left->length < right->length ? -1 : 1;
                continue;
            }
            skip = 15U;
        }
        int result = compare_bytes(left->text + skip, left->length - skip, right->text + skip, right->length - skip);
        if (result) return left->rank < 0 ? -result : result;
    }
    if (numeric_tiebreak(options)) return compare_bytes(a->text, a->length, b->text, b->length);
    return 0;
}

static int open_input(SortInput *input, const char *path) {
    input->path = path;
    if (tool_open_input(path, &input->fd, &input->should_close) != 0) return error("cannot open ", path);
    return 0;
}

static void free_record(SortRecord *record) {
    tool_byte_buffer_free(&record->storage);
    rt_arena_destroy(&record->keys);
}

static void close_input(SortInput *input) {
    tool_close_input(input->fd, input->should_close);
    free_record(&input->current);
}

/* Collection and plain checks borrow complete records. Before refilling,
   preserve a check's last borrowed line, including across input files. */
static int read_line(SortInput *input, const SortOptions *options, SortRecord *previous) {
    SortRecord *record = &input->current;
    ToolByteBuffer *storage = &record->storage;
    storage->size = 0U;
    for (;;) {
        if (input->pos == input->length) {
            if (previous && previous->line.length && previous->line.text != (const char *)previous->storage.data) {
                previous->storage.size = 0U;
                if (tool_byte_buffer_append(&previous->storage, previous->line.text, previous->line.length) != 0) goto failed;
                previous->line.text = (const char *)previous->storage.data;
            }
            long bytes = platform_read(input->fd, input->buffer, sizeof(input->buffer));
            if (bytes < 0) {
                error("read error on ", input->path);
                return -1;
            }
            if (!bytes) {
                if (!storage->size) return 0;
                break;
            }
            input->pos = 0U;
            input->length = (size_t)bytes;
        }
        size_t start = input->pos;
        input->pos += rt_find_byte(input->buffer + start, input->length - start, '\n');
        size_t length = input->pos - start;
        int complete = input->pos < input->length;
        if (complete) ++input->pos;
        if (complete && !storage->size && (!options || previous || (!options->unique && !options->check_only))) {
            record->line.text = length ? input->buffer + start : "";
            record->line.length = length;
            goto prepare;
        }
        if (length > storage->capacity - storage->size && tool_byte_buffer_reserve_extra(storage, length) != 0) goto failed;
        if (length) {
            memcpy(storage->data + storage->size, input->buffer + start, length);
            storage->size += length;
        }
        if (complete) break;
    }
    record->line.text = storage->size ? (const char *)storage->data : "";
    record->line.length = storage->size;
prepare:
    if (!options) return 1;
    if (options->key_count) {
        rt_arena_reset(&record->keys);
        if (prepare_line(&record->line, options, &record->keys, 0) != 0) goto failed;
    } else {
        record->line.prefix = text_prefix(record->line.text, record->line.length);
    }
    return 1;
failed:
    memory_error();
    return -1;
}

static void swap_records(SortRecord *a, SortRecord *b) {
    SortRecord temp = *a;
    *a = *b;
    *b = temp;
}

static int check_sorted(int count, char **paths, const SortOptions *options) {
    SortRecord previous = {0};
    int result = 0;
    for (int i = 0; i < count && !result; ++i) {
        SortInput input = {0};
        if (open_input(&input, paths[i]) != 0) {
            result = 2;
            break;
        }
        int status;
        while ((status = read_line(&input, options, options->key_count ? 0 : &previous)) > 0) {
            const SortLine *line = &input.current.line;
            if (previous.line.text) {
                int cmp = compare_lines(&previous.line, line, options);
                if (cmp > 0 || (!cmp && options->unique)) {
                    if (!options->quiet_check) {
                        rt_write_cstr(2, "sort: disorder: ");
                        rt_write_all(2, line->text, line->length);
                        rt_write_char(2, '\n');
                    }
                    result = 1;
                    break;
                }
            }
            swap_records(&previous, &input.current);
        }
        if (status < 0) result = 2;
        close_input(&input);
    }
    free_record(&previous);
    return result;
}

static int write_line(ToolOutputBuffer *output, const SortLine *line) {
    if (tool_output_buffer_write(output, line->text, line->length) != 0) return -1;
    return tool_output_buffer_write_char(output, '\n');
}

/* Slots in the original input array break ties in command-line/run order. */
static int precedes(const SortInput *a, const SortInput *b, const SortOptions *options) {
    int cmp = compare_lines(&a->current.line, &b->current.line, options);
    return cmp < 0 || (!cmp && a < b);
}

static void sift_down(SortInput **heap, size_t count, size_t i, const SortOptions *options) {
    SortInput *entry = heap[i];
    while (i < count / 2U) {
        size_t child = 2U * i + 1U;
        if (child + 1U < count && precedes(heap[child + 1U], heap[child], options)) ++child;
        if (!precedes(heap[child], entry, options)) break;
        heap[i] = heap[child];
        i = child;
    }
    heap[i] = entry;
}

static int merge_inputs(size_t count, char **paths, int fd, const SortOptions *options,
                        const SortCollection *tail) {
    SortInput *inputs = rt_malloc_array(count, sizeof(*inputs));
    SortInput **heap = rt_malloc_array(count, sizeof(*heap));
    SortRecord previous = {0};
    const SortLine *last = 0;
    size_t index = 0, remaining = tail ? tail->lines.count : 0;
    ToolOutputBuffer output;
    size_t opened = 0U, active = 0U;
    int result = 2;

    if (!inputs || !heap) {
        memory_error();
        goto done;
    }
    tool_output_buffer_init(&output, fd);
    for (size_t i = 0; i < count; ++i) {
        SortInput *input = inputs + i;
        rt_memset(input, 0, sizeof(*input));
        if (open_input(input, paths[i]) != 0) goto done;
        ++opened;
        int status = read_line(input, options, 0);
        if (status < 0) goto done;
        if (status) heap[active++] = input;
    }
    for (size_t i = active / 2U; i; --i) sift_down(heap, active, i - 1U, options);
    while (active || remaining) {
        /* The in-memory run is last in input order and loses ties to disk runs. */
        const SortLine *memory = remaining ? tail->order[index] : 0;
        SortInput *input = active ? heap[0] : 0;
        int in_memory = memory && (!input || compare_lines(memory, &input->current.line, options) < 0);
        const SortLine *line = in_memory ? memory : &input->current.line;
        if (!last || compare_lines(last, line, options)) {
            if (write_line(&output, line) != 0) {
                write_error();
                goto done;
            }
            if (options->unique) {
                if (!in_memory) swap_records(&previous, &input->current);
                last = in_memory ? memory : &previous.line;
            }
        }
        if (in_memory) { ++index; --remaining; continue; }
        int status = read_line(input, options, 0);
        if (status < 0) goto done;
        if (!status) heap[0] = heap[--active];
        if (active > 1U) sift_down(heap, active, 0U, options);
    }
    result = tool_output_buffer_flush(&output) == 0 ? 0 : write_error();
done:
    for (size_t i = 0; i < opened; ++i) close_input(inputs + i);
    free_record(&previous);
    rt_free(heap);
    rt_free(inputs);
    return result;
}

static void merge_order(SortLine **order, SortLine **scratch, size_t middle, size_t count,
                        const SortOptions *options) {
    if (middle >= count || compare_lines(order[middle - 1U], order[middle], options) <= 0) return;
    if (compare_lines(order[count - 1U], order[0], options) < 0) {
        memcpy(scratch, order + middle, (count - middle) * sizeof(*order));
        memcpy(scratch + count - middle, order, middle * sizeof(*order));
        memcpy(order, scratch, count * sizeof(*order));
        return;
    }
    memcpy(scratch, order, middle * sizeof(*order));
    size_t left = 0U, right = middle, out = 0U;
    while (left < middle && right < count) {
        if (compare_lines(scratch[left], order[right], options) <= 0) {
            order[out++] = scratch[left++];
        } else {
            order[out++] = order[right++];
        }
    }
    if (left < middle) memcpy(order + out, scratch + left, (middle - left) * sizeof(*order));
}

/* Count the next varying byte during scatter, while the prefix is hot.
   Stable byte passes preserve ties even for reverse ordering. */
static void radix_sort(SortLine **order, SortLine **scratch, size_t n,
                       unsigned long long varying, int reverse) {
    if (!varying) return;
    SortLine **src = order, **dst = scratch;
    unsigned int mask = reverse ? 255U : 0U;
    size_t counts[2][256] = {{0}};
    unsigned int shift = 0, pass = 0;
    while (!(varying & 255U)) { shift += 8; varying >>= 8; }
    for (size_t i = 0; i < n; ++i) ++counts[0][(unsigned char)(src[i]->prefix >> shift) ^ mask];
    while (varying) {
        size_t *bins = counts[pass], *next = counts[pass ^ 1U];
        unsigned int next_shift = shift;
        do { next_shift += 8; varying >>= 8; } while (varying && !(varying & 255U));
        if (varying) memset(next, 0, sizeof(counts[0]));
        size_t sum = 0;
        for (size_t i = 0; i < 256; ++i) {
            size_t length = bins[i];
            bins[i] = sum;
            sum += length;
        }
        for (size_t i = 0; i < n; ++i) {
            unsigned long long prefix = src[i]->prefix;
            unsigned key = (unsigned char)(prefix >> shift) ^ mask;
            dst[bins[key]++] = src[i];
            if (varying) ++next[(unsigned char)(prefix >> next_shift) ^ mask];
        }
        pass ^= 1U;
        shift = next_shift;
        SortLine **swap = src;
        src = dst;
        dst = swap;
    }
    if (src != order) memcpy(order, src, n * sizeof(*order));
}

static void sort_chunk(SortLine **order, SortLine **scratch, size_t count, const SortOptions *options) {
    if (count <= 12U) {
        for (size_t i = 1U; i < count; ++i) {
            SortLine *item = order[i];
            size_t pos = i;
            while (pos && compare_lines(item, order[pos - 1U], options) < 0) {
                order[pos] = order[pos - 1U];
                --pos;
            }
            order[pos] = item;
        }
        return;
    }
    size_t middle = count / 2U;
    sort_chunk(order, scratch, middle, options);
    sort_chunk(order + middle, scratch + middle, count - middle, options);
    merge_order(order, scratch, middle, count, options);
}

static void sort_prefix_ties(SortLine **order, SortLine **scratch, size_t length, const SortOptions *options) {
    for (size_t first = 0; first < length;) {
        size_t end = first + 1U;
        while (end < length && order[end]->prefix == order[first]->prefix) ++end;
        if (end > first + 1U) sort_chunk(order + first, scratch, end - first, options);
        first = end;
    }
}

typedef struct {
    SortCollection *collection;
    size_t span;
    size_t middle;
    const SortOptions *options;
} SortBatch;

static int prepare_chunk(const SortBatch *batch, size_t start, size_t length, RtArena *arena) {
    SortCollection *collection = batch->collection;
    const SortOptions *options = batch->options;
    SortLine **order = collection->order + start;
    SortLine *lines = (SortLine *)collection->lines.data + start;
    SortKey *keys = 0;
    int ascending = 1, descending = 1;
    int radix = length >= 1024U && (options->mode == SORT_NUMERIC || options->mode == SORT_TEXT);
    unsigned long long varying = 0;

    if (options->key_count) {
        if (length > (size_t)-1 / options->key_count) return -1;
        keys = rt_arena_alloc_array(arena, length * options->key_count, sizeof(*keys));
        if (!keys) return -1;
    }
    for (size_t i = 0; i < length; ++i) {
        SortLine *line = &lines[i];
        line->text = (const char *)collection->storage.data + line->offset;
        if (keys) {
            if (prepare_line(line, options, arena, keys) != 0) return -1;
            if (radix && options->mode == SORT_NUMERIC) {
                for (size_t k = 0; k < options->key_count; ++k) {
                    if (keys[k].length > 7U) {
                        radix = 0;
                        break;
                    }
                }
            }
            keys += options->key_count;
        } else if (options->mode == SORT_TEXT) line->prefix = text_prefix(line->text, line->length);
        if (radix) varying |= line->prefix ^ lines[0].prefix;
        order[i] = line;
        if (i && (ascending || descending)) {
            if (compare_lines(order[i - 1U], line, options) > 0) ascending = 0;
            else descending = 0;
        }
    }
    if (ascending) return 0;
    /* Reversing a run containing ties would destroy stable ordering. */
    if (descending) {
        for (size_t i = 0; i < length; ++i) order[i] = lines + length - 1U - i;
    } else if (radix && options->mode == SORT_TEXT) {
        /* Prefix order is final except within ties, where the remaining
           bytes, lengths and secondary keys still decide the order. */
        SortLine **scratch = order + collection->lines.count;
        unsigned long long original = lines[0].prefix;
        size_t offset = 0;
        if (!varying && !options->key_count) {
            /* Plain records may share a long path or other fixed header.
               Find a prefix common to the whole chunk, not just a sample. */
            offset = lines[0].length;
            for (size_t i = 1; i < length && offset; ++i) {
                if (lines[i].length < offset) offset = lines[i].length;
                if (memcmp(lines[0].text, lines[i].text, offset)) {
                    size_t j = 0;
                    while (j < offset && lines[0].text[j] == lines[i].text[j]) ++j;
                    offset = j;
                }
            }
            if (offset) {
                for (size_t i = 0; i < length; ++i) {
                    lines[i].prefix = text_prefix(lines[i].text + offset, lines[i].length - offset);
                    varying |= lines[i].prefix ^ lines[0].prefix;
                }
            }
        }
        radix_sort(order, scratch, length, varying, options->reverse);
        sort_prefix_ties(order, scratch, length, options);
        if (offset) {
            for (size_t i = 0; i < length; ++i) lines[i].prefix = original;
        }
    } else if (radix) {
        /* Stable passes from the last field to the first leave the primary
           prefix in place for cross-worker merges and unique comparisons. */
        for (size_t k = options->key_count ? options->key_count : 1; k > 0; --k) {
            if (options->key_count > 1) {
                varying = 0;
                for (size_t i = 0; i < length; ++i) {
                    lines[i].prefix = key_prefix(&lines[i].keys[k - 1U], SORT_NUMERIC);
                    varying |= lines[i].prefix ^ lines[0].prefix;
                }
            }
            radix_sort(order, order + collection->lines.count, length, varying, options->reverse);
        }
        if (numeric_tiebreak(options)) {
            sort_prefix_ties(order, order + collection->lines.count, length, options);
        }
    } else {
        sort_chunk(order, order + collection->lines.count, length, options);
    }
    return 0;
}

static int sort_ranges(size_t begin, size_t end, unsigned int worker, void *context) {
    const SortBatch *batch = context;
    SortCollection *collection = batch->collection;
    size_t count = collection->lines.count;
    RtArena *arena = collection->initialized ? rt_task_pool_worker_arena(&collection->pool, worker) : &collection->keys;
    for (size_t i = begin; i < end; ++i) {
        size_t start = i * batch->span;
        size_t length = count - start;
        if (length > batch->span) length = batch->span;
        if (batch->middle) {
            SortLine **order = collection->order + start;
            merge_order(order, order + count, batch->middle, length, batch->options);
        } else if (prepare_chunk(batch, start, length, arena) != 0) {
            return -1;
        }
    }
    return 0;
}

static int sort_lines(SortCollection *collection, const SortOptions *options) {
    size_t count = collection->lines.count;
    if (!count) return 0;
    if (count > collection->capacity) {
        SortLine **order = rt_realloc_array(collection->order, 2U * count, sizeof(*order));
        if (!order) return memory_error();
        collection->order = order;
        collection->capacity = count;
    }
    size_t chunks = count / SORT_PARALLEL_MIN_LINES;
    if (chunks > collection->workers) chunks = collection->workers;
    if (chunks > 1U && !collection->initialized) {
        if (rt_task_pool_init(&collection->pool, (unsigned int)chunks) != 0) {
            collection->workers = 1U;
            chunks = 1U;
        } else {
            collection->initialized = 1;
        }
    }
    if (!chunks) chunks = 1U;
    SortBatch batch = {collection, (count + chunks - 1U) / chunks, 0U, options};
    for (;;) {
        size_t jobs = (count + batch.span - 1U) / batch.span;
        RtTaskPool *pool = collection->initialized ? &collection->pool : 0;
        if (rt_parallel_for(pool, jobs, 1U, sort_ranges, &batch) != 0) {
            return error("cannot prepare or sort input", 0);
        }
        if (jobs == 1U) return 0;
        batch.middle = batch.span;
        batch.span *= 2U;
    }
}

static int write_sorted(int fd, SortCollection *collection, const SortOptions *options) {
    ToolOutputBuffer output;
    tool_output_buffer_init(&output, fd);
    for (size_t i = 0U; i < collection->lines.count; ++i) {
        const SortLine *line = collection->order[i];
        if (options->unique && i && !compare_lines(collection->order[i - 1U], line, options)) continue;
        if (tool_output_buffer_write(&output, line->text, line->length + 1U) != 0) return write_error();
    }
    return tool_output_buffer_flush(&output) == 0 ? 0 : write_error();
}

static int create_run(ToolArray *runs) {
    SortRun *run = tool_array_append(runs);
    if (!run) {
        memory_error();
        return -1;
    }
    int fd = platform_create_temp_file(run->path, sizeof(run->path), "/tmp/newos-sort-", 0600U);
    if (fd < 0) {
        --runs->count;
        error("cannot create temporary file", 0);
    }
    return fd;
}

static int cleanup_runs(ToolArray *runs) {
    int result = 0;
    for (size_t i = 0; i < runs->count; ++i) {
        SortRun *run = tool_array_get(runs, i);
        if (platform_remove_file(run->path) != 0) result = error("cannot remove ", run->path);
    }
    tool_array_free(runs);
    return result;
}

static int close_output(int fd, int status) {
    if (platform_close(fd) != 0 && !status) return write_error();
    return status;
}

static int flush_run(SortCollection *collection, ToolArray *runs) {
    const SortOptions *options = collection->active;
    if (sort_lines(collection, options) != 0) return 2;
    int fd = create_run(runs);
    if (fd < 0) return 2;
    int result = close_output(fd, write_sorted(fd, collection, options));
    collection->lines.count = 0U;
    collection->storage.size = 0U;
    rt_arena_reset(&collection->keys);
    if (collection->initialized) {
        for (unsigned int i = 0; i < rt_task_pool_width(&collection->pool); ++i) {
            rt_arena_reset(rt_task_pool_worker_arena(&collection->pool, i));
        }
    }
    return result;
}

static int store_line(SortCollection *collection, const SortLine *line, size_t cost) {
    ToolArray *lines = &collection->lines;
    ToolByteBuffer *storage = &collection->storage;
    if (line->length >= (size_t)-1 - storage->size) return -1;
    size_t needed = storage->size + line->length + 1U;
    /* Avoid repeated reallocations on large runs without reserving the full
       chunk for small inputs. Offsets remain valid if storage moves. */
    if (lines->count == lines->capacity &&
        tool_array_reserve(lines, lines->count ? SORT_RUN_BYTES / cost : 4096U) != 0) return -1;
    if (needed > storage->capacity) {
        size_t capacity = needed <= 65536U ? 65536U : SORT_STORAGE_RESERVE;
        if (tool_byte_buffer_reserve(storage, needed > capacity ? needed : capacity) != 0) return -1;
    }
    SortLine *stored = (SortLine *)lines->data + lines->count++;
    stored->offset = storage->size;
    stored->length = line->length;
    stored->prefix = line->prefix;
    memcpy(storage->data + storage->size, line->text, line->length);
    storage->data[needed - 1U] = '\n';
    storage->size = needed;
    return 0;
}

/* Bias exact signed integer prefixes so zero signals an unrepresentable
   key and also serves as the empty hash slot. */
static unsigned int integer_key(const char *text, size_t length) {
    size_t i = 0;
    while (i < length && blank(text[i])) ++i;
    int negative = i < length && text[i] == '-';
    if (negative || (i < length && text[i] == '+')) ++i;
    unsigned int magnitude = 0;
    while (i < length && digit(text[i])) {
        if (magnitude >= 100000000U) return 0;
        magnitude = magnitude * 10U + (unsigned int)(text[i++] - '0');
    }
    if (i < length && text[i] == '.') {
        ++i;
        while (i < length && text[i] == '0') ++i;
        if (i < length && digit(text[i])) return 0;
    }
    return negative ? 1000000000U - magnitude : 1000000000U + magnitude;
}

static unsigned long long packed_number(const SortOptions *options, const SortLine *line) {
    const SortField *fields = (const SortField *)options->fields.data;
    if (!fields && line->length && digit(line->text[0]) && (line->length == 1U || blank(line->text[1])))
        return 1000000000U + (unsigned int)(line->text[0] - '0');
    FieldCursor cursor = {1, 0};
    unsigned long long value = 0;
    for (size_t i = 0; i < options->key_count; ++i) {
        SortKey key = {line->text, line->length, 0};
        if (fields) key = extract_key(line, fields + i, options, &cursor);
        unsigned int part = integer_key(key.text, key.length);
        if (!part) return 0;
        value = (value << 32) | part;
    }
    return value;
}

static int collect_input(const char *path, SortCollection *collection, const SortOptions *options, ToolArray *runs) {
    SortInput input = {0};
    if (open_input(&input, path) != 0) return 2;
    int status;
    while ((status = read_line(&input, 0, 0)) > 0) {
        SortLine *line = &input.current.line;
        const SortOptions *active = collection->active;
        if (active != options) {
            line->prefix = packed_number(options, line);
            if (!line->prefix) active = options;
            else if (collection->seen) {
                /* Collisions only evict a hint. The final stable -u pass
                   still checks every retained row. */
                size_t slot = (line->prefix * 11400714819323198485ULL) >> (64U - SORT_SEEN_BITS);
                if (collection->seen[slot] == line->prefix) continue;
                collection->seen[slot] = line->prefix;
            }
        }
        size_t rows = collection->lines.count + 1U;
        size_t cost = active == options ? collection->row_cost : sizeof(SortLine) + 2U * sizeof(SortLine *);
        size_t room = rows > SORT_RUN_BYTES / cost ? 0 : SORT_RUN_BYTES - rows * cost;
        if (active == options) room /= collection->byte_cost;
        if (collection->lines.count && (collection->storage.size >= room ||
            line->length >= room - collection->storage.size)) {
            if (flush_run(collection, runs) != 0) {
                status = -1;
                break;
            }
            /* Disk runs and their final in-memory tail use full comparison keys. */
            active = options;
        }
        collection->active = active;
        /* A lone oversized record gets its own run instead of being rejected. */
        if (store_line(collection, line, cost) != 0) {
            memory_error();
            status = -1;
            break;
        }
    }
    close_input(&input);
    return status < 0 ? 2 : 0;
}

static int merge_runs(ToolArray *runs, int output_fd, const SortOptions *options, const SortCollection *tail) {
    for (;;) {
        ToolArray next;
        tool_array_init(&next, sizeof(SortRun));
        int final = runs->count <= SORT_MERGE_FAN_IN;
        for (size_t i = 0; i < runs->count; i += SORT_MERGE_FAN_IN) {
            char *paths[SORT_MERGE_FAN_IN];
            size_t count = runs->count - i;
            if (count > SORT_MERGE_FAN_IN) count = SORT_MERGE_FAN_IN;
            for (size_t j = 0; j < count; ++j) {
                SortRun *run = tool_array_get(runs, i + j);
                paths[j] = run->path;
            }
            if (final) return merge_inputs(count, paths, output_fd, options, tail);
            int fd = create_run(&next);
            if (fd < 0 || close_output(fd, merge_inputs(count, paths, fd, options, 0)) != 0) {
                cleanup_runs(&next);
                return 2;
            }
        }
        if (cleanup_runs(runs) != 0) {
            cleanup_runs(&next);
            return 2;
        }
        *runs = next;
    }
}

static int open_output(const char *path) {
    int fd = platform_open_write(path, 0644U);
    if (fd < 0) error("cannot open output ", path);
    return fd;
}

/* Finish reading every merge input before opening -o. This also covers
   aliases, hard links and redirected stdin that name the destination. */
static int merge_output(int count, char **paths, ToolArray *runs, const SortOptions *options,
                        const SortCollection *tail) {
    ToolArray staged;
    tool_array_init(&staged, sizeof(SortRun));
    int fd = options->output_path ? create_run(&staged) : 1;
    if (fd < 0) {
        cleanup_runs(&staged);
        return 2;
    }
    int result = runs ? merge_runs(runs, fd, options, tail) : merge_inputs((size_t)count, paths, fd, options, 0);
    if (!options->output_path) return result;
    result = close_output(fd, result);
    if (!result) {
        SortRun *run = tool_array_get(&staged, 0U);
        int src = platform_open_read(run->path);
        if (src < 0) {
            result = error("cannot open ", run->path);
        } else {
            fd = open_output(options->output_path);
            if (fd < 0) result = 2;
            else {
                if (tool_stream_from_byte(src, fd, 1ULL) != 0) result = error("cannot copy merged output", 0);
                result = close_output(fd, result);
            }
            platform_close(src);
        }
    }
    if (cleanup_runs(&staged) != 0) return 2;
    return result;
}

static int sort_inputs(int count, char **paths, const SortOptions *options) {
    SortCollection collection = {0};
    ToolArray runs;
    int result = 2;
    /* Charge both pointer arrays, key descriptors and worst-case transformed
       key bytes, including overlapping -k ranges, before retaining a row. */
    size_t filtered = options->dictionary_order || options->ignore_nonprinting ||
                      (options->ignore_case && !options->normalize);
    size_t expanded = filtered + (options->normalize ? 3U : 0U);
    if (options->mode == SORT_VERSION) expanded += options->normalize ? 12U : 4U;
    if (options->mode == SORT_NUMERIC || options->mode == SORT_HUMAN) expanded = 1U;
    size_t per_key = sizeof(SortKey) + (options->mode == SORT_HUMAN ? 19U : 0U);
    if (options->key_count > SORT_RUN_BYTES / per_key) return memory_error();
    collection.row_cost = sizeof(SortLine) + 2U * sizeof(SortLine *) + options->key_count * per_key;
    collection.byte_cost = 1U + options->key_count * expanded;
    /* One or two small integers fit exactly in the radix prefix. If a
       fraction or large integer occurs, reprepare the run from its text. */
    SortOptions packed = *options;
    packed.key_count = 0;
    collection.active = options;
    if (options->mode == SORT_NUMERIC && options->key_count <= 2) {
        collection.active = &packed;
        if (options->unique) {
            collection.seen = rt_malloc_array(SORT_SEEN_SLOTS, sizeof(*collection.seen));
            if (!collection.seen) return memory_error();
            rt_memset(collection.seen, 0, SORT_SEEN_SLOTS * sizeof(*collection.seen));
        }
    }
    tool_array_init(&runs, sizeof(SortRun));
    tool_array_init(&collection.lines, sizeof(SortLine));
    rt_arena_init(&collection.keys, 256U * 1024U);
    collection.workers = tool_worker_count_from_env("NEWOS_SORT_WORKERS", SORT_DEFAULT_MAX_WORKERS);
    for (int i = 0; i < count; ++i) {
        if (collect_input(paths[i], &collection, options, &runs) != 0) goto done;
    }
    if (sort_lines(&collection, collection.active) != 0) goto done;
    if (runs.count) {
        result = merge_output(count, paths, &runs, options, &collection);
    } else {
        int fd = options->output_path ? open_output(options->output_path) : 1;
        if (fd < 0) goto done;
        result = write_sorted(fd, &collection, collection.active);
        if (options->output_path) result = close_output(fd, result);
    }
done:
    if (collection.initialized) rt_task_pool_destroy(&collection.pool);
    rt_free(collection.seen);
    rt_free(collection.order);
    tool_array_free(&collection.lines);
    tool_byte_buffer_free(&collection.storage);
    rt_arena_destroy(&collection.keys);
    if (cleanup_runs(&runs) != 0) return 2;
    return result;
}

static int run_sort(int argc, char **argv, SortOptions *options) {
    int argi = 1;
    while (argi < argc && argv[argi][0] == '-' && argv[argi][1]) {
        const char *arg = argv[argi++];
        if (rt_strcmp(arg, "--") == 0) break;
        if (!rt_strcmp(arg, "-h") || !rt_strcmp(arg, "--help")) return write_usage(1) == 0 ? 0 : write_error();
        if (arg[1] == '-') {
            if (!rt_strcmp(arg, "--dictionary-order")) options->dictionary_order = 1;
            else if (!rt_strcmp(arg, "--ignore-nonprinting")) options->ignore_nonprinting = 1;
            else if (!rt_strcmp(arg, "--normalize")) options->normalize = 1;
            else if (!rt_strcmp(arg, "--stable")) options->stable = 1;
            else if (!rt_strcmp(arg, "--human-numeric-sort")) options->mode = SORT_HUMAN;
            else if (!rt_strcmp(arg, "--month-sort")) options->mode = SORT_MONTH;
            else if (!rt_strcmp(arg, "--version-sort")) options->mode = SORT_VERSION;
            else goto usage;
            continue;
        }
        const char *flag = arg + 1;
        while (*flag) {
            char option = *flag++;
            switch (option) {
                case 'b': options->ignore_leading_blanks = 1; break;
                case 'c': options->check_only = 1; break;
                case 'C': options->check_only = options->quiet_check = 1; break;
                case 'd': options->dictionary_order = 1; break;
                case 'f': options->ignore_case = 1; break;
                case 'i': options->ignore_nonprinting = 1; break;
                case 'M': options->mode = SORT_MONTH; break;
                case 'm': options->merge_mode = 1; break;
                case 'n': options->mode = SORT_NUMERIC; break;
                case 'r': options->reverse = 1; break;
                case 's': options->stable = 1; break;
                case 'u': options->unique = 1; break;
                case 'V': options->mode = SORT_VERSION; break;
                case 'k': case 't': case 'o': {
                    const char *value = flag;
                    if (*flag) flag += rt_strlen(flag);
                    else if (argi < argc) value = argv[argi++];
                    if (!*value) goto usage;
                    if (option == 'k') {
                        int status = parse_key_spec(value, options);
                        if (status < 0) goto usage;
                        if (status) return status;
                    } else if (option == 't') {
                        if (value[1]) goto usage;
                        options->separator = *value;
                    } else {
                        options->output_path = value;
                    }
                    break;
                }
                default: goto usage;
            }
        }
    }
    if (options->check_only && (options->merge_mode || options->output_path)) goto usage;
    options->key_count = options->fields.count;
    if (!options->key_count && (options->mode != SORT_TEXT || options->ignore_leading_blanks ||
        options->ignore_case || options->dictionary_order || options->ignore_nonprinting || options->normalize)) {
        options->key_count = 1U;
    }
    char *stdin_path = "-";
    int count = argi == argc ? 1 : argc - argi;
    char **paths = argi == argc ? &stdin_path : argv + argi;
    if (options->check_only) return check_sorted(count, paths, options);
    if (options->merge_mode) return merge_output(count, paths, 0, options, 0);
    return sort_inputs(count, paths, options);
usage:
    write_usage(2);
    return 2;
}

int main(int argc, char **argv) {
    SortOptions options = {0};
    tool_array_init(&options.fields, sizeof(SortField));
    int result = run_sort(argc, argv, &options);
    tool_array_free(&options.fields);
    return result;
}
