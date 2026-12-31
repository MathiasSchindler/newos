#include "bench.h"
#include "concurrency.h"
#include "runtime.h"
#include "tool_util.h"

/* These cases exercise project APIs with no direct libc equivalent. */
static char text[262144 + 1];
static char key[32768];
static ToolOutputBuffer output;
static int sink, input;

static Result utf8(size_t n) {
    return rt_utf8_validate(text, n) == 0;
}

static Result width(size_t n) {
    return rt_text_display_width_n(text, n, 0);
}

static Result normalize(size_t n) {
    size_t used;
    if (rt_unicode_normalized_key(text, n, 0, key, sizeof(key), &used)) return 0;
    return used;
}

static Result copy_string(size_t n) {
    rt_copy_string(key, sizeof(key), text);
    return key[n] == 0;
}

static Result join_path(size_t n) {
    return !rt_join_path(text, "file", key, n + 6);
}

static size_t repeat(const char *s, size_t count) {
    size_t len = rt_strlen(s);
    for (size_t i = 0; i < count; ++i) memcpy(text + i * len, s, len);
    text[len * count] = 0;
    return len * count;
}

static int text_cases(void) {
    const size_t lengths[] = {8, 127, 4095};
    for (size_t i = 0; i < COUNT(lengths); ++i) {
        size_t len = repeat("x", lengths[i]);
        RUN("copy_string", len, len, copy_string, 1);
        CHECK(copy_string(len) && !memcmp(text, key, len + 1));
        RUN("join_path", len, len + 5, join_path, 1);
        CHECK(join_path(len) && !memcmp(text, key, len) && !rt_strcmp(key + len, "/file"));
        CHECK(rt_join_path(text, "file", key, len + 5) != 0);
    }
    size_t n = repeat("a", 4096);
    RUN("utf8.ascii", n, n, utf8, 1);
    RUN("width.ascii", n, n, width, n);
    RUN("normalize.ascii", n, n, normalize, n);
    CHECK(normalize(n) == n && !memcmp(text, key, n));
    text[n - 1] = (char)0xc3;
    RUN("utf8.truncated", n, n, utf8, 0);
    text[0] = (char)0xff;
    RUN("utf8.invalid_first", n, 1, utf8, 0);

    n = repeat("\xf0\x9f\x98\x80", 1024);
    RUN("utf8.four_byte", n, n, utf8, 1);
    n = repeat("\xe7\x95\x8c", 1024);
    RUN("width.cjk", n, n, width, 2048);
    n = repeat("\033[31ma\033[0m", 400);
    RUN("width.ansi", n, n, width, 400);
    n = repeat("e\xcc\x81", 1024);
    RUN("width.combining", n, n, width, 1024);

    n = repeat("x", 84);
    memcpy(text, "caf\xc3\xa9", 5);
    RUN("normalize.mixed", n, n, normalize, 85);
    CHECK(normalize(n) == 85 && !memcmp(key, "cafe\xcc\x81", 6) && !memcmp(key + 6, text + 5, n - 5));
    n = repeat("\xea\xb0\x81", 1024);
    RUN("normalize.hangul", n, n, normalize, 9216);
    CHECK(normalize(n) == 9216);
    for (size_t i = 0; i < 9216; i += 9)
        CHECK(!memcmp(key + i, "\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8", 9));

    /* Same multiset and output, different canonical ordering cost. */
    static const size_t marks[] = {16, 64, 65, 256, 1024};
    for (size_t j = 0; j < COUNT(marks); ++j) {
        n = marks[j];
        for (int reverse = 0; reverse < 2; ++reverse) {
            for (size_t i = 0; i < n; ++i) {
                size_t index = reverse ? n - 1 - i : i;
                memcpy(text + 2 * i, index < n / 2 ? "\xcc\xa3" : "\xcc\x81", 2);
            }
            RUN(reverse ? "normalize.reorder" : "normalize.ordered", n * 2, n * 2, normalize, n * 2);
            CHECK(normalize(2 * n) == 2 * n);
            for (size_t i = 0; i < n; ++i)
                CHECK(!memcmp(key + 2 * i, i < n / 2 ? "\xcc\xa3" : "\xcc\x81", 2));
        }
    }
    return 0;
}

static ToolRegexPattern pattern;

static Result search(size_t n) {
    size_t start, end;
    int match = tool_regex_search_prepared(&pattern, text, 0, &start, &end);
    if (match < 0 || (match && end != n)) return ~0ULL;
    return match ? start + 1 : 0;
}

static int regex_cases(void) {
    size_t start, end;
    int changed;
    char replaced[64];
    CHECK(!tool_regex_prepare(&pattern, "ababab"));
    CHECK(tool_regex_search_prepared(&pattern, "zzabababab", 3, &start, &end) == 1 &&
          start == 4 && end == 10);
    CHECK(!tool_regex_search_prepared(&pattern, "ababa", 0, &start, &end));
    CHECK(!tool_regex_replace_prepared(&pattern, "<&>", "abababababab", 1,
          replaced, sizeof(replaced), &changed) && changed && !rt_strcmp(replaced, "<ababab><ababab>"));
    CHECK(!tool_regex_prepare(&pattern, "^foo"));
    CHECK(tool_regex_search_prepared(&pattern, "xxfoo\nfoo", 1, &start, &end) == 1 &&
          start == 6 && end == 9);
    CHECK(!tool_regex_prepare(&pattern, "^foo|bar"));
    CHECK(tool_regex_search_prepared(&pattern, "xxbar", 0, &start, &end) == 1 && start == 2);
    CHECK(!tool_regex_prepare(&pattern, "a{0,2}b"));
    CHECK(tool_regex_search_prepared(&pattern, "xxb", 1, &start, &end) == 1 && start == 2);
    CHECK(!tool_regex_prepare(&pattern, "hit[0-9]+"));
    CHECK(tool_regex_search_prepared(&pattern, "hit1 \xc3\xa9hit23", 4, &start, &end) == 1 &&
          start == 7 && end == 12);
    for (size_t n = 80; n <= 81920; n *= 32) {
        repeat("a", n);
        CHECK(!tool_regex_prepare(&pattern, "TAIL"));
        RUN("regex.miss", n, n, search, 0);
        memcpy(text + n - 4, "TAIL", 4);
        RUN("regex.tail", n, n, search, n - 3);
    }
    repeat("a", 4096);
    char needle[257];
    for (size_t k = 4; k <= 256; k *= 8) {
        memset(needle, 'a', k - 1);
        needle[k - 1] = 'b';
        needle[k] = 0;
        CHECK(!tool_regex_prepare(&pattern, needle));
        RUN("regex.shared_prefix", k, 4096, search, 0);
    }
    memcpy(text, "item123", 8);
    CHECK(!tool_regex_prepare(&pattern, "^[a-z]+[0-9]+$"));
    RUN("regex.anchored", 7, 7, search, 1);
    return 0;
}

static RtArena arena;

static Result arena_batch(size_t n) {
    rt_arena_reset(&arena);
    for (size_t i = 0; i < n; ++i) {
        volatile unsigned char *p = rt_arena_alloc(&arena, 64);
        if (!p) return 0;
        p[0] = (unsigned char)i;
    }
    return 1;
}

static size_t fragment;
static int reserved;

static Result append_fragments(size_t n) {
    ToolByteBuffer buf = {0};
    if (reserved && tool_byte_buffer_reserve(&buf, n)) return 0;
    for (size_t i = 0; i < n; i += fragment) {
        if (tool_byte_buffer_append(&buf, text + i, fragment)) {
            tool_byte_buffer_free(&buf);
            return 0;
        }
    }
    Result ok = buf.size == n && buf.data[0] == 'x' && buf.data[n - 1] == 'x';
    tool_byte_buffer_free(&buf);
    return ok;
}

static int storage_cases(void) {
    /* Force a small gap in the first block and almost none in the second. */
    size_t page = platform_page_size();
    rt_arena_init(&arena, page);
    unsigned char *first = rt_arena_alloc(&arena, page);
    unsigned char *second = rt_arena_alloc(&arena, page);
    CHECK(first && second && first != second);
    CHECK(rt_arena_alloc(&arena, page - 64) == second + page);
    CHECK(rt_arena_alloc(&arena, 128) == first + page);
    CHECK(!rt_arena_alloc(&arena, (size_t)-1));
    rt_arena_reset(&arena);
    CHECK(rt_arena_alloc(&arena, page) == second && rt_arena_alloc(&arena, page) == first);
    rt_arena_destroy(&arena);
    for (size_t i = 64; i <= 65536; i *= 4) {
        rt_arena_init(&arena, 16384);
        RUN("arena.64B", i, 0, arena_batch, 1);
        rt_arena_destroy(&arena);
    }
    memset(text, 'x', 65536);
    for (reserved = 0; reserved <= 1; ++reserved) {
        fragment = 1;
        RUN(reserved ? "append.1B.reserved" : "append.1B.growing", 65536, 65536, append_fragments, 1);
        fragment = 64;
        RUN(reserved ? "append.64B.reserved" : "append.64B.growing", 65536, 65536, append_fragments, 1);
        fragment = 4096;
        RUN(reserved ? "append.4K.reserved" : "append.4K.growing", 65536, 65536, append_fragments, 1);
    }
    return 0;
}

static Result read_records(size_t stride) {
    ToolRecordReader reader;
    ToolByteBuffer record = {0};
    size_t consumed = 0, count = 0;
    if (platform_seek(input, 0, PLATFORM_SEEK_SET)) return 0;
    tool_record_reader_init(&reader, input, '\n');
    for (;;) {
        int present;
        if (tool_record_reader_next_buffer(&reader, &record, &present)) break;
        if (!present) {
            tool_byte_buffer_free(&record);
            return consumed == sizeof(text) - 1 ? count : 0;
        }
        size_t remaining = sizeof(text) - 1 - consumed;
        size_t expected = remaining < stride ? remaining : stride - 1;
        if (record.size != expected || record.data[record.size] != 0) break;
        consumed += expected + (remaining >= stride);
        ++count;
    }
    tool_byte_buffer_free(&record);
    return 0;
}

static Result write_buffered(size_t size) {
    tool_output_buffer_init(&output, sink);
    for (size_t i = 0; i < 65536; i += size)
        if (tool_output_buffer_write(&output, text + i, size)) return 0;
    return !tool_output_buffer_flush(&output);
}

static Result render_integer(size_t n) {
    (void)n;
    ToolFormat f = {.spec = 'd', .precision = -1};
    tool_output_buffer_init(&output, -1);
    return tool_format_integer(&output, &f, 12345, 0) ? 0 : output.length;
}

static Result render_float(size_t n) {
    (void)n;
    ToolFormat f = {.spec = 'f', .precision = 3};
    tool_output_buffer_init(&output, -1);
    return tool_format_float(&output, &f, 12345.625) ? 0 : output.length;
}

static Result write_lines(size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (rt_write_line(sink, "phase1 ready")) return 0;
    return 1;
}

static Result write_lines_buffered(size_t n) {
    tool_output_buffer_init(&output, sink);
    for (size_t i = 0; i < n; ++i)
        if (tool_output_buffer_write_cstr(&output, "phase1 ready") ||
            tool_output_buffer_write_char(&output, '\n')) return 0;
    return !tool_output_buffer_flush(&output);
}

static int io_cases(void) {
    const size_t block = TOOL_RECORD_READER_BUFFER_SIZE;
    const size_t length = sizeof(text) - 1;
    const size_t strides[] = {1, 16, 80, block - 1, block, block + 1, 65536, length + 1};
    for (size_t k = 0; k < COUNT(strides); ++k) {
        size_t stride = strides[k];
        memset(text, 'x', length);
        for (size_t i = stride; i <= length; i += stride) text[i - 1] = '\n';
        char path[1024];
        int fd = platform_create_temp_file(path, sizeof(path), "records-", 0600);
        CHECK(fd >= 0);
        int error = rt_write_all(fd, text, length);
        if (platform_close(fd)) error = 1;
        input = platform_open_read(path);
        CHECK(!platform_remove_file(path) && input >= 0 && !error);
        RUN("record.stride", stride, length, read_records, (length + stride - 1) / stride);
        if (stride == block + 1U) {
            ToolRecordReader fixed;
            int present;
            CHECK(!platform_seek(input, 0, PLATFORM_SEEK_SET));
            tool_record_reader_init(&fixed, input, '\n');
            CHECK(!tool_record_reader_next(&fixed, key, block + 1U, &present) && present);
            CHECK(!memcmp(key, text, block) && !key[block]);
            CHECK(tool_record_reader_next(&fixed, key, block, &present) == -1);
        }
        CHECK(!platform_close(input));
    }
    sink = platform_open_write_mode("/dev/null", 0600, 0);
    CHECK(sink >= 0);
    const size_t chunks[] = {1, 16, 256, 4096, 16384, 65536};
    for (size_t i = 0; i < COUNT(chunks); ++i) {
        RUN("write.buffered", chunks[i], 65536, write_buffered, 1);
    }
    RUN("line.direct", 1024, 13312, write_lines, 1);
    RUN("line.buffered", 1024, 13312, write_lines_buffered, 1);
    CHECK(!platform_close(sink));
    RUN("render.integer", 5, 5, render_integer, 5);
    CHECK(render_integer(5) == 5 && !memcmp(output.buffer, "12345", 5));
    RUN("render.float", 9, 9, render_float, 9);
    CHECK(render_float(9) == 9 && !memcmp(output.buffer, "12345.625", 9));
    return 0;
}

static RtTaskPool pool;
static unsigned int sums[1024];

static int sum_range(size_t first, size_t end, unsigned int worker, void *arg) {
    (void)worker;
    (void)arg;
    for (size_t i = first; i < end; ++i) {
        unsigned int sum = 0;
        for (size_t j = 0; j < 256; ++j) sum += (unsigned char)text[256 * i + j];
        sums[i] = sum;
    }
    return 0;
}

static Result dispatch_grain(size_t n, size_t grain) {
    memset(sums, 0, n * sizeof(*sums));
    if (rt_parallel_for(&pool, n, grain, sum_range, 0)) return 0;
    Result total = 0;
    for (size_t i = 0; i < n; ++i) total += sums[i];
    return total;
}

static Result dispatch(size_t n) {
    return dispatch_grain(n, 1);
}

static Result dispatch_sized(size_t n) {
    return dispatch_grain(n, rt_parallel_grain(n, n * 256));
}

/* Hold the same 64 live objects per batch in both allocation modes. */
static int allocate_range(size_t first, size_t end, unsigned int worker, void *use_arena) {
    RtArena *local = use_arena ? rt_task_pool_worker_arena(&pool, worker) : 0;
    if (use_arena && !local) return -1;
    for (size_t i = first; i < end; ++i) {
        unsigned char *slots[64];
        if (local) rt_arena_reset(local);
        for (size_t j = 0; j < COUNT(slots); ++j) {
            slots[j] = local ? rt_arena_alloc(local, 64) : rt_malloc(64);
            if (!slots[j]) return -1;
            slots[j][0] = (unsigned char)j;
        }
        for (size_t j = 0; j < COUNT(slots); ++j) {
            if (slots[j][0] != j) return -1;
            if (!local) rt_free(slots[j]);
        }
    }
    return 0;
}

static Result shared_heap(size_t n) {
    return !rt_parallel_for(&pool, n / 64, 1, allocate_range, 0);
}

static Result worker_arena(size_t n) {
    return !rt_parallel_for(&pool, n / 64, 1, allocate_range, &pool);
}

static int worker_cases(void) {
    CHECK(rt_parallel_grain(1024, 1024) == 1024);
    CHECK(rt_parallel_grain(2, 1048576) == 1);
    memset(text, 1, sizeof(text));
    for (unsigned int workers = 1; workers <= 4; workers *= 4) {
        if (workers > 1 && !platform_worker_threads_supported()) break;
        CHECK(!rt_task_pool_init(&pool, workers) && rt_task_pool_width(&pool) == workers);
        for (size_t n = 4; n <= COUNT(sums); n *= 16) {
            RUN(workers == 1 ? "pool.serial" : "pool.four", n, n * 256, dispatch, n * 256);
            if (workers == 4) RUN("pool.sized", n, n * 256, dispatch_sized, n * 256);
        }
        RUN(workers == 1 ? "pool.serial.heap" : "pool.four.heap", 32768, 0, shared_heap, 1);
        RUN(workers == 1 ? "pool.serial.arena" : "pool.four.arena", 32768, 0, worker_arena, 1);
        rt_task_pool_destroy(&pool);
    }
    return 0;
}

static int small_heap_checks(void) {
    /* Interleave reused slots with previously untouched slots across page runs. */
    unsigned char *slots[192];
    for (size_t i = 0; i < COUNT(slots); ++i) {
        slots[i] = rt_malloc(2048);
        CHECK(slots[i] && !((uintptr_t)slots[i] & 15U));
        slots[i][0] = slots[i][2047] = (unsigned char)i;
        if (i == 95) {
            for (size_t j = 0; j <= i; j += 2) rt_free(slots[j]);
        }
    }
    for (size_t i = 0; i < COUNT(slots); ++i) {
        if (i < 96 && !(i & 1U)) continue;
        CHECK(slots[i][0] == i && slots[i][2047] == i);
        rt_free(slots[i]);
    }
    return 0;
}

int runtime_workloads(void) {
    return text_cases() || regex_cases() || storage_cases() || io_cases() || worker_cases() || small_heap_checks();
}
