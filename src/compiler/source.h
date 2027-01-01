#ifndef NEWOS_COMPILER_SOURCE_H
#define NEWOS_COMPILER_SOURCE_H

#include <stddef.h>

#define COMPILER_PATH_CAPACITY 512
#define COMPILER_MAX_SOURCE_SIZE (1024U * 1024U)

typedef struct {
    char path[COMPILER_PATH_CAPACITY];
    char data[COMPILER_MAX_SOURCE_SIZE + 1U];
    size_t size;
} CompilerSource;

typedef struct {
    const char *data;
    size_t size;
    struct CompilerPlainLine *plain_lines;
} CompilerCachedSource;

int compiler_load_source(const char *path, CompilerSource *source_out);
/* Borrowed until compiler_source_cache_clear(); source bytes are immutable. */
CompilerCachedSource *compiler_source_cache_lookup(const char *path);
void compiler_source_cache_set_enabled(int enabled);
void compiler_source_cache_clear(void);

#endif
