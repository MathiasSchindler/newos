#include "source.h"

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define COMPILER_SOURCE_CACHE_CAPACITY 256U

typedef struct {
    char path[COMPILER_PATH_CAPACITY];
    CompilerCachedSource source;
    unsigned int next;
} CompilerSourceCacheEntry;

static CompilerSourceCacheEntry source_cache[COMPILER_SOURCE_CACHE_CAPACITY];
static unsigned int source_buckets[COMPILER_SOURCE_CACHE_CAPACITY];
static size_t source_cache_count;
static int source_cache_enabled;

static unsigned int source_bucket(const char *path) {
    unsigned int hash = 2166136261U;
    while (*path != '\0') {
        hash ^= (unsigned int)(unsigned char)*path++;
        hash *= 16777619U;
    }
    return hash % COMPILER_SOURCE_CACHE_CAPACITY;
}

CompilerCachedSource *compiler_source_cache_lookup(const char *path) {
    unsigned int slot;
    if (!source_cache_enabled || !source_cache_count || path == 0) {
        return 0;
    }
    for (slot = source_buckets[source_bucket(path)]; slot != 0; slot = source_cache[slot - 1U].next) {
        if (rt_strcmp(source_cache[slot - 1U].path, path) == 0) {
            return &source_cache[slot - 1U].source;
        }
    }
    return 0;
}

static void source_cache_store(const char *path, const CompilerSource *source) {
    CompilerSourceCacheEntry *entry;
    unsigned int bucket;
    char *copy;

    if (!source_cache_enabled || path == 0 || path[0] == '\0' || (path[0] == '-' && path[1] == '\0') ||
        source_cache_count >= COMPILER_SOURCE_CACHE_CAPACITY || rt_strlen(path) >= COMPILER_PATH_CAPACITY) {
        return;
    }
    copy = (char *)rt_malloc(source->size + 1U);
    if (copy == 0) {
        return;
    }
    memcpy(copy, source->data, source->size + 1U);
    bucket = source_bucket(path);
    entry = &source_cache[source_cache_count++];
    rt_copy_string(entry->path, sizeof(entry->path), path);
    entry->source.data = copy;
    entry->source.size = source->size;
    entry->source.plain_lines = 0;
    entry->next = source_buckets[bucket];
    source_buckets[bucket] = (unsigned int)source_cache_count;
}

void compiler_source_cache_set_enabled(int enabled) {
    if (!enabled) {
        compiler_source_cache_clear();
    }
    source_cache_enabled = enabled ? 1 : 0;
}

void compiler_source_cache_clear(void) {
    size_t i;

    for (i = 0; i < source_cache_count; ++i) {
        rt_free((void *)source_cache[i].source.data);
        rt_free(source_cache[i].source.plain_lines);
    }
    rt_memset(source_buckets, 0, sizeof(source_buckets));
    source_cache_count = 0U;
}

int compiler_load_source(const char *path, CompilerSource *source_out) {
    int fd;
    int should_close;
    size_t total = 0;
    CompilerCachedSource *cached;

    if (source_out == 0) {
        return -1;
    }

    source_out->size = 0;
    source_out->data[0] = '\0';
    rt_copy_string(source_out->path, sizeof(source_out->path), (path != 0) ? path : "-");

    cached = compiler_source_cache_lookup(path);
    if (cached != 0) {
        memcpy(source_out->data, cached->data, cached->size + 1U);
        source_out->size = cached->size;
        return 0;
    }

    if (tool_open_input(path, &fd, &should_close) != 0) {
        return -1;
    }

    for (;;) {
        size_t remaining = sizeof(source_out->data) - total - 1U;
        long bytes_read;

        if (remaining == 0) {
            tool_close_input(fd, should_close);
            return -2;
        }

        bytes_read = platform_read(fd, source_out->data + total, remaining);
        if (bytes_read == 0) {
            break;
        }
        if (bytes_read < 0) {
            tool_close_input(fd, should_close);
            return -1;
        }

        total += (size_t)bytes_read;
    }

    source_out->data[total] = '\0';
    source_out->size = total;
    tool_close_input(fd, should_close);
    source_cache_store(path, source_out);
    return 0;
}
