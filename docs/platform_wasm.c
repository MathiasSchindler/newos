#include "platform.h"
#include "runtime.h"
#include "source.h"
#include <stdint.h>

_Static_assert(sizeof(void *) == 4 && sizeof(size_t) == 4 && sizeof(long long) == 8,
               "the JS interface requires wasm32 with 64-bit compiler integers");

/* Clang lowers checked array sizes to this compiler-rt ABI. LLVM can
   recombine limb products into a recursive __multi3, so use shifts/adds. */
typedef unsigned __int128 Wide;
Wide __multi3(Wide a, Wide b) {
    Wide product = 0;
    while (b) {
        if (b & 1) product += a;
        a <<= 1;
        b >>= 1;
    }
    return product;
}

/* The newos runtime releases arena mappings on every backend invocation.
   Recycle those pages instead of growing linear memory on every edit. */
enum { PAGE = 65536, MAX_PAGES = 1024 };
extern unsigned char __heap_base;
static unsigned char used[MAX_PAGES];

size_t platform_page_size(void) { return PAGE; }

void *platform_allocate_pages(size_t bytes) {
    if (!bytes || bytes % PAGE || bytes > PAGE * MAX_PAGES) return 0;
    size_t first = ((uintptr_t)&__heap_base + PAGE - 1) / PAGE;
    size_t pages = bytes / PAGE;
    for (size_t i = first; i < MAX_PAGES; ++i) {
        if (used[i]) {
            first = i + 1;
            continue;
        }
        if (i + 1 - first != pages) continue;
        size_t current = __builtin_wasm_memory_size(0);
        if (i >= current && __builtin_wasm_memory_grow(0, i + 1 - current) == (size_t)-1) return 0;
        rt_memset(used + first, 1, pages);
        return (void *)(first * PAGE);
    }
    return 0;
}

int platform_free_pages(void *ptr, size_t size) {
    size_t page = (uintptr_t)ptr / PAGE;
    if ((uintptr_t)ptr % PAGE || size % PAGE || page >= MAX_PAGES ||
        size / PAGE > MAX_PAGES - page || !used[page]) return -1;
    rt_memset(used + page, 0, size / PAGE);
    return 0;
}

static unsigned char input[COMPILER_MAX_SOURCE_SIZE];
static unsigned char output[2 * COMPILER_MAX_SOURCE_SIZE];
static size_t output_size;
static int output_full;

__attribute__((export_name("ncc_input")))
unsigned char *ncc_input(void) { return input; }
__attribute__((export_name("ncc_capacity")))
size_t ncc_capacity(void) { return sizeof(input) - 1; }
__attribute__((export_name("ncc_output")))
const unsigned char *ncc_output(void) { return output; }
__attribute__((export_name("ncc_output_size")))
size_t ncc_output_size(void) { return output_size; }

void wasm_clear_output(void) {
    output_size = 0;
    output_full = 0;
}

int wasm_output_full(void) { return output_full; }

long platform_write(int fd, const void *data, size_t count) {
    if (fd != 1 || count > sizeof(output) - output_size) {
        output_full = 1;
        return -1;
    }
    memcpy(output + output_size, data, count);
    output_size += count;
    return (long)count;
}

/* Embed target headers as source text, never as wasm32 host declarations. */
static const unsigned char stddef_h[] = {
#embed "../../src/shared/stddef.h"
};
static const unsigned char stdint_h[] = {
#embed "../../src/shared/stdint.h"
};
static const unsigned char limits_h[] = {
#embed "../../src/shared/limits.h"
};
static const unsigned char stdbool_h[] = {
#embed "../../src/shared/stdbool.h"
};
static const unsigned char neon_h[] = {
#embed "../../src/arch/aarch64/ncc/arm_neon.h"
};

typedef struct {
    const char *name;
    const unsigned char *data;
    size_t size;
    size_t cursor;
} SourceFile;

static SourceFile files[] = {
    {"main.c", input, 0, 0},
    {"src/shared/stddef.h", stddef_h, sizeof(stddef_h), 0},
    {"src/shared/stdint.h", stdint_h, sizeof(stdint_h), 0},
    {"src/shared/limits.h", limits_h, sizeof(limits_h), 0},
    {"src/shared/stdbool.h", stdbool_h, sizeof(stdbool_h), 0},
    {"src/arch/aarch64/ncc/arm_neon.h", neon_h, sizeof(neon_h), 0}
};

int wasm_begin(size_t length) {
    wasm_clear_output();
    if (length > ncc_capacity() || rt_find_byte(input, length, 0) != length) return -1;
    files[0].size = length;
    return 0;
}

int platform_open_read(const char *path) {
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        if (rt_strcmp(files[i].name, path)) continue;
        files[i].cursor = 0;
        return (int)i + 3;
    }
    return -1;
}

long platform_read(int fd, void *data, size_t count) {
    if (fd < 3 || (size_t)(fd - 3) >= sizeof(files) / sizeof(files[0])) return -1;
    SourceFile *file = &files[fd - 3];
    if (count > file->size - file->cursor) count = file->size - file->cursor;
    memcpy(data, file->data + file->cursor, count);
    file->cursor += count;
    return (long)count;
}

int platform_close(int fd) {
    return fd >= 3 && (size_t)(fd - 3) < sizeof(files) / sizeof(files[0]) ? 0 : -1;
}

/* There is no writable filesystem for the external assembler fallback. */
int platform_create_temp_file(char *, size_t, const char *, unsigned int) {
    return -1;
}
