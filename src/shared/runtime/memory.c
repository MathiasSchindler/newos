#include "runtime.h"
#include "platform.h"

#include <stdint.h>

#if defined(__aarch64__) && !defined(__AARCH64EB__) && !defined(NEWOS_MEMORY_DISABLE_NEON) && \
    (defined(__NCC_NEON__) || (defined(__ARM_NEON) && (defined(__GNUC__) || defined(__clang__))))
#include "../../arch/aarch64/memory.h"
#define RT_VECTOR_MEMORY 1
#elif defined(__x86_64__) && defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include "../../arch/x86_64/memory.h"
#if !defined(NEWOS_MEMORY_DISABLE_SSE2)
#define RT_SSE2_MEMORY 1
#endif
#if !defined(NEWOS_DISABLE_AVX2)
size_t x86_skip_long(uintptr_t p, size_t n, unsigned char byte) {
    return (x86_features() & X86_AVX2) ? x86_wide_skip(p, n, byte) : 0;
}

size_t x86_compare_long(uintptr_t a, uintptr_t b, size_t n, int strings) {
    return (x86_features() & X86_AVX2) ? x86_wide_equal(a, b, n, strings) : 0;
}
#endif
#endif

#define NEWOS_RUNTIME_ALLOC_LOCK_NONE 0
#define NEWOS_RUNTIME_ALLOC_LOCK_ATOMIC 1
#define NEWOS_RUNTIME_ALLOC_LOCK_PTHREAD 2
#define NEWOS_RUNTIME_ALLOC_LOCK_PLATFORM 3

#ifndef NEWOS_RUNTIME_ALLOC_LOCK
#if defined(NEWOS_RUNTIME_THREAD_SAFE_ALLOC) && NEWOS_RUNTIME_THREAD_SAFE_ALLOC && defined(NEWOS_HAVE_PTHREAD) && NEWOS_HAVE_PTHREAD
#define NEWOS_RUNTIME_ALLOC_LOCK NEWOS_RUNTIME_ALLOC_LOCK_PTHREAD
#elif defined(NEWOS_RUNTIME_THREAD_SAFE_ALLOC) && NEWOS_RUNTIME_THREAD_SAFE_ALLOC
#define NEWOS_RUNTIME_ALLOC_LOCK NEWOS_RUNTIME_ALLOC_LOCK_ATOMIC
#else
#define NEWOS_RUNTIME_ALLOC_LOCK NEWOS_RUNTIME_ALLOC_LOCK_NONE
#endif
#endif

#if NEWOS_RUNTIME_ALLOC_LOCK == NEWOS_RUNTIME_ALLOC_LOCK_PTHREAD && defined(NEWOS_HAVE_PTHREAD) && NEWOS_HAVE_PTHREAD
#include <pthread.h>
#define RT_ALLOC_LOCK_PTHREAD 1
#else
#define RT_ALLOC_LOCK_PTHREAD 0
#endif

#define RT_ALIGN ((size_t)16U)
#define RT_SMALL_CLASS_COUNT 8U
#define RT_SMALL_MAX_SIZE ((size_t)2048U)
#define RT_SMALL_MAGIC 0x534d414cU
#define RT_LARGE_MAGIC 0x4c415247U
#define RT_ARENA_DEFAULT_BLOCK_SIZE ((size_t)16384U)

#ifndef RT_LARGE_CACHE_MAX_BYTES
#define RT_LARGE_CACHE_MAX_BYTES 8388608U
#define RT_LARGE_CACHE_ALLOW_HEADER 1
#endif

#ifndef RT_LARGE_CACHE_MAX_COUNT
#define RT_LARGE_CACHE_MAX_COUNT 128U
#endif

typedef struct RtHeapBlock {
    struct RtHeapBlock *next;
    size_t requested;
    size_t mapping_size;
    unsigned int class_index;
    unsigned int magic;
} RtHeapBlock;

struct RtArenaBlock {
    RtArenaBlock *next;
    size_t used;
    /* Keep the frequently updated offset out of a paired load with size. */
    size_t mapping_size;
    size_t size;
    unsigned char data[];
};

static const size_t rt_small_classes[RT_SMALL_CLASS_COUNT] = {
    16U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U
};

static RtHeapBlock *rt_small_free[RT_SMALL_CLASS_COUNT];
static unsigned char *rt_small_next[RT_SMALL_CLASS_COUNT];
static size_t rt_small_remaining[RT_SMALL_CLASS_COUNT];
#if RT_LARGE_CACHE_MAX_BYTES > 0U && RT_LARGE_CACHE_MAX_COUNT > 0U
/* Keep the best-fit scan and the next cache hit off the mapped pages. */
static struct {
    RtHeapBlock *block;
    size_t mapping_size;
} rt_large_cache[RT_LARGE_CACHE_MAX_COUNT];
static size_t rt_large_cache_bytes;
static size_t rt_large_cache_count;
#endif

#if RT_ALLOC_LOCK_PTHREAD
static pthread_mutex_t rt_alloc_mutex = PTHREAD_MUTEX_INITIALIZER;

static void rt_alloc_lock(void) {
    (void)pthread_mutex_lock(&rt_alloc_mutex);
}

static void rt_alloc_unlock(void) {
    (void)pthread_mutex_unlock(&rt_alloc_mutex);
}
#elif NEWOS_RUNTIME_ALLOC_LOCK == NEWOS_RUNTIME_ALLOC_LOCK_ATOMIC
static volatile int rt_alloc_atomic_lock;

static void rt_alloc_lock(void) {
    while (__atomic_exchange_n(&rt_alloc_atomic_lock, 1, __ATOMIC_ACQUIRE) != 0) {
        while (__atomic_load_n(&rt_alloc_atomic_lock, __ATOMIC_RELAXED) != 0) {
        }
    }
}

static void rt_alloc_unlock(void) {
    __atomic_store_n(&rt_alloc_atomic_lock, 0, __ATOMIC_RELEASE);
}
#elif NEWOS_RUNTIME_ALLOC_LOCK == NEWOS_RUNTIME_ALLOC_LOCK_PLATFORM
static PlatformMutex rt_alloc_mutex;

static void rt_alloc_lock(void) {
    platform_mutex_lock(&rt_alloc_mutex);
}

static void rt_alloc_unlock(void) {
    platform_mutex_unlock(&rt_alloc_mutex);
}
#else
static void rt_alloc_lock(void) {
}

static void rt_alloc_unlock(void) {
}
#endif

static size_t rt_align_up(size_t value, size_t alignment) {
    if (value > ((size_t)-1) - (alignment - 1U)) return 0;
    return (value + alignment - 1U) & ~(alignment - 1U);
}

static size_t rt_page_align(size_t size) {
    return rt_align_up(size, platform_page_size());
}

static int rt_mul_overflow(size_t left, size_t right, size_t *out) {
    if (left != 0U && right > ((size_t)-1) / left) return 1;
    *out = left * right;
    return 0;
}

static unsigned int rt_class_for_size(size_t size) {
#if defined(__GNUC__) || defined(__clang__)
    /* Classes double from 16 bytes. Count the bits in (size - 1) / 16. */
    unsigned int units = (unsigned int)((size - 1U) >> 4);
    return units ? (unsigned int)(sizeof(units) * 8U) - (unsigned int)__builtin_clz(units) : 0U;
#else
    unsigned int class_index;
    for (class_index = 0U; class_index < RT_SMALL_CLASS_COUNT; ++class_index) {
        if (size <= rt_small_classes[class_index]) return class_index;
    }
    return RT_SMALL_CLASS_COUNT;
#endif
}

/* Reserve a full run, but only touch new slots as demand exceeds the free list. */
static RtHeapBlock *rt_new_small_block(unsigned int index) {
    size_t stride = sizeof(RtHeapBlock) + rt_small_classes[index];
    if (rt_small_remaining[index] < stride) {
        size_t bytes = rt_page_align(stride * 64U);
        if (bytes < stride) return 0;
        unsigned char *base = platform_allocate_pages(bytes);
        if (!base) return 0;
        rt_small_next[index] = base;
        rt_small_remaining[index] = bytes;
    }
    RtHeapBlock *block = (RtHeapBlock *)rt_small_next[index];
    rt_small_next[index] += stride;
    rt_small_remaining[index] -= stride;
    block->mapping_size = 0U;
    block->class_index = index;
    block->magic = RT_SMALL_MAGIC;
    return block;
}

static RtHeapBlock *rt_large_cache_take(size_t mapping_size) {
#if RT_LARGE_CACHE_MAX_BYTES > 0U && RT_LARGE_CACHE_MAX_COUNT > 0U
    size_t best = rt_large_cache_count;
    size_t best_size = (size_t)-1;
    for (size_t i = rt_large_cache_count; i > 0;) {
        size_t size = rt_large_cache[--i].mapping_size;
        if (size >= mapping_size && size < best_size) {
            best = i;
            best_size = size;
            if (size == mapping_size) break;
        }
    }
    if (best == rt_large_cache_count) return 0;
    RtHeapBlock *block = rt_large_cache[best].block;
    rt_large_cache_bytes -= best_size;
    --rt_large_cache_count;
    if (best != rt_large_cache_count) rt_large_cache[best] = rt_large_cache[rt_large_cache_count];
    return block;
#else
    (void)mapping_size;
    return 0;
#endif
}

static int rt_large_cache_put(RtHeapBlock *block) {
#if RT_LARGE_CACHE_MAX_BYTES > 0U && RT_LARGE_CACHE_MAX_COUNT > 0U
    size_t size = block->mapping_size;
    size_t limit = RT_LARGE_CACHE_MAX_BYTES;
#ifdef RT_LARGE_CACHE_ALLOW_HEADER
    /* A power-of-two payload at the default limit needs one more page.
       Allow that mapping alone, without relaxing explicit cache budgets. */
    if (size > limit && block->requested <= limit) limit = rt_page_align(limit + sizeof(*block));
#endif
    if (size > limit) return 0;
    while (rt_large_cache_bytes > limit - size || rt_large_cache_count >= RT_LARGE_CACHE_MAX_COUNT) {
        size_t i = --rt_large_cache_count;
        rt_large_cache_bytes -= rt_large_cache[i].mapping_size;
        (void)platform_free_pages(rt_large_cache[i].block, rt_large_cache[i].mapping_size);
    }
    block->requested = 0U;
    rt_large_cache[rt_large_cache_count].block = block;
    rt_large_cache[rt_large_cache_count].mapping_size = size;
    rt_large_cache_bytes += size;
    ++rt_large_cache_count;
    return 1;
#else
    (void)block;
    return 0;
#endif
}

/* Byte-aligned aliasing loads let the compiler choose legal instructions
   even on strict-alignment targets. Volatile stores avoid libc recursion. */
#if defined(__GNUC__) || defined(__clang__) || defined(__NCC_UNALIGNED_WORD__)
typedef size_t RtWord __attribute__((__aligned__(1), __may_alias__));
#else
typedef unsigned char RtWord;
#endif

#if defined(RT_SSE2_MEMORY)
typedef X86Bytes RtCopyLane;
#else
typedef RtWord RtCopyLane;
#endif

static void *rt_copy_forward(void *dst, const void *src, size_t count) {
#if defined(RT_SSE2_MEMORY)
    return x86_copy_forward(dst, src, count);
#else
    volatile unsigned char *out = (volatile unsigned char *)dst;
    const volatile unsigned char *in = (const volatile unsigned char *)src;

#if defined(RT_VECTOR_MEMORY)
    while (count >= 64U) {
        aarch64_copy64(out, in);
        out += 64U;
        in += 64U;
        count -= 64U;
    }
    if (count >= 32U) {
        aarch64_copy32(out, in);
        out += 32U;
        in += 32U;
        count -= 32U;
    }
#else
    while (count >= 4U * sizeof(RtCopyLane)) {
        volatile RtCopyLane *to = (volatile RtCopyLane *)out;
        const volatile RtCopyLane *from = (const volatile RtCopyLane *)in;
        to[0] = from[0];
        to[1] = from[1];
        to[2] = from[2];
        to[3] = from[3];
        out += 4U * sizeof(RtCopyLane);
        in += 4U * sizeof(RtCopyLane);
        count -= 4U * sizeof(RtCopyLane);
    }
#endif
    while (count >= sizeof(RtWord)) {
        *(volatile RtWord *)out = *(const volatile RtWord *)in;
        out += sizeof(RtWord);
        in += sizeof(RtWord);
        count -= sizeof(RtWord);
    }

    while (count != 0U) {
        *out++ = *in++;
        --count;
    }
    return dst;
#endif
}

void *memcpy(void *dst, const void *src, size_t count) {
    return rt_copy_forward(dst, src, count);
}

int memcmp(const void *left, const void *right, size_t count) {
    const unsigned char *left_bytes = (const unsigned char *)left;
    const unsigned char *right_bytes = (const unsigned char *)right;
#if defined(RT_VECTOR_MEMORY)
    if (count >= 16U) {
        if (*left_bytes != *right_bytes) return (int)*left_bytes - (int)*right_bytes;
        return aarch64_compare_bytes(left_bytes, right_bytes, count);
    }
#elif defined(RT_SSE2_MEMORY)
    if (count >= 16U) return x86_compare_bytes(left_bytes, right_bytes, count);
#endif
    size_t index = 0;
    while (count - index >= sizeof(RtWord) &&
           *(const RtWord *)(left_bytes + index) == *(const RtWord *)(right_bytes + index))
        index += sizeof(RtWord);
    for (; index < count; ++index) {
        if (left_bytes[index] != right_bytes[index]) {
            return (int)left_bytes[index] - (int)right_bytes[index];
        }
    }
    return 0;
}

size_t rt_find_byte(const void *data, size_t length, unsigned char byte) {
    const unsigned char *p = data;
#if defined(RT_VECTOR_MEMORY)
    if (length >= 16U) return aarch64_skip_pair(p, length, byte, byte);
#elif defined(RT_SSE2_MEMORY)
    if (length >= 16U) return x86_find_byte(p, length, byte);
#endif
    const size_t ones = (size_t)-1 / 255U;
    size_t i = 0;
    while (length - i >= sizeof(RtWord)) {
        size_t word = *(const RtWord *)(p + i) ^ (ones * byte);
        if ((word - ones) & ~word & (ones * 128U)) break;
        i += sizeof(RtWord);
    }
    while (i < length && p[i] != byte) ++i;
    return i;
}

void *memset(void *buffer, int byte_value, size_t count) {
#if defined(RT_SSE2_MEMORY)
    x86_fill(buffer, (unsigned char)byte_value, count);
#else
    volatile unsigned char *out = (volatile unsigned char *)buffer;
    unsigned char value = (unsigned char)byte_value;
    RtWord word = (RtWord)(((size_t)-1 / 255U) * value);
    while (count >= 4U * sizeof(RtWord)) {
        volatile RtWord *to = (volatile RtWord *)out;
        to[0] = word;
        to[1] = word;
        to[2] = word;
        to[3] = word;
        out += 4U * sizeof(RtWord);
        count -= 4U * sizeof(RtWord);
    }
    while (count >= sizeof(RtWord)) {
        *(volatile RtWord *)out = word;
        out += sizeof(RtWord);
        count -= sizeof(RtWord);
    }
    while (count != 0U) {
        *out++ = value;
        --count;
    }
#endif
    return buffer;
}

void *memmove(void *dst, const void *src, size_t count) {
    volatile unsigned char *out = (volatile unsigned char *)dst;
    const volatile unsigned char *in = (const volatile unsigned char *)src;

    if (out == in || count == 0U) return dst;
    if ((uintptr_t)out - (uintptr_t)in >= count) return rt_copy_forward(dst, src, count);

#if defined(RT_SSE2_MEMORY)
    if (count >= 1024U) count = x86_move_backward_bulk(dst, src, count);
#endif
    out += count;
    in += count;
    /* Descending order is essential even within a block for overlapping shifts. */
    while (count >= 4U * sizeof(RtCopyLane)) {
        out -= 4U * sizeof(RtCopyLane);
        in -= 4U * sizeof(RtCopyLane);
        volatile RtCopyLane *to = (volatile RtCopyLane *)out;
        const volatile RtCopyLane *from = (const volatile RtCopyLane *)in;
        to[3] = from[3];
        to[2] = from[2];
        to[1] = from[1];
        to[0] = from[0];
        count -= 4U * sizeof(RtCopyLane);
    }
    while (count >= sizeof(RtWord)) {
        out -= sizeof(RtWord);
        in -= sizeof(RtWord);
        *(volatile RtWord *)out = *(const volatile RtWord *)in;
        count -= sizeof(RtWord);
    }
    while (count != 0U) {
        *--out = *--in;
        --count;
    }

    return dst;
}

void rt_memset(void *buffer, int byte_value, size_t count) {
    (void)memset(buffer, byte_value, count);
}

static void *rt_malloc_unlocked(size_t size) {
    if (size == 0U) return 0;
    if (size <= RT_SMALL_MAX_SIZE) {
        unsigned int class_index = rt_class_for_size(size);
        RtHeapBlock *block = rt_small_free[class_index];
        if (block) {
            rt_small_free[class_index] = block->next;
        } else {
            block = rt_new_small_block(class_index);
            if (!block) return 0;
        }
        block->next = 0;
        block->requested = size;
        return (void *)(block + 1);
    }

    if (size > ((size_t)-1) - sizeof(RtHeapBlock)) return 0;
    {
        size_t mapping_size = rt_page_align(sizeof(RtHeapBlock) + size);
        RtHeapBlock *block;
        if (mapping_size < size) return 0;
        block = rt_large_cache_take(mapping_size);
        if (!block) {
            block = (RtHeapBlock *)platform_allocate_pages(mapping_size);
            if (!block) return 0;
            block->next = 0;
            block->mapping_size = mapping_size;
            block->class_index = RT_SMALL_CLASS_COUNT;
            block->magic = RT_LARGE_MAGIC;
        }
        block->requested = size;
        return (void *)(block + 1);
    }
}

void *rt_malloc(size_t size) {
    void *ptr;

    rt_alloc_lock();
    ptr = rt_malloc_unlocked(size);
    rt_alloc_unlock();
    return ptr;
}

static void rt_free_unlocked(void *ptr) {
    if (ptr == 0) return;
    RtHeapBlock *block = (RtHeapBlock *)ptr - 1;
    if (block->magic == RT_SMALL_MAGIC && block->class_index < RT_SMALL_CLASS_COUNT) {
        unsigned int class_index = block->class_index;
        block->requested = 0U;
        block->next = rt_small_free[class_index];
        rt_small_free[class_index] = block;
    } else if (block->magic == RT_LARGE_MAGIC) {
        if (!rt_large_cache_put(block)) (void)platform_free_pages(block, block->mapping_size);
    }
}

void rt_free(void *ptr) {
    rt_alloc_lock();
    rt_free_unlocked(ptr);
    rt_alloc_unlock();
}

void *rt_realloc(void *ptr, size_t size) {
    void *next;

    if (ptr == 0) return rt_malloc(size);
    if (size == 0U) {
        rt_free(ptr);
        return 0;
    }

    rt_alloc_lock();
    RtHeapBlock *block = (RtHeapBlock *)ptr - 1;
    size_t old_size = block->requested;
    int fits;
    if (block->magic == RT_SMALL_MAGIC && block->class_index < RT_SMALL_CLASS_COUNT) {
        fits = size <= rt_small_classes[block->class_index];
    } else if (block->magic == RT_LARGE_MAGIC) {
        fits = size > RT_SMALL_MAX_SIZE && size <= block->mapping_size - sizeof(*block);
    } else {
        rt_alloc_unlock();
        return 0;
    }
    if (fits) {
        block->requested = size;
        rt_alloc_unlock();
        return ptr;
    }

    next = rt_malloc_unlocked(size);
    if (next == 0) {
        rt_alloc_unlock();
        return 0;
    }
    memcpy(next, ptr, old_size < size ? old_size : size);
    rt_free_unlocked(ptr);
    rt_alloc_unlock();
    return next;
}

void *rt_malloc_array(size_t count, size_t item_size) {
    size_t size;
    if (rt_mul_overflow(count, item_size, &size)) return 0;
    return rt_malloc(size);
}

void *rt_realloc_array(void *ptr, size_t count, size_t item_size) {
    size_t size;
    if (rt_mul_overflow(count, item_size, &size)) return 0;
    return rt_realloc(ptr, size);
}

void rt_arena_init(RtArena *arena, size_t default_block_size) {
    size_t aligned_size;
    if (arena == 0) return;
    arena->blocks = 0;
    arena->current = 0;
    arena->unvisited = 0;
    arena->largest_gap = 0;
    if (default_block_size == 0U) {
        arena->default_block_size = RT_ARENA_DEFAULT_BLOCK_SIZE;
        return;
    }
    aligned_size = rt_align_up(default_block_size, RT_ALIGN);
    arena->default_block_size = aligned_size == 0U ? RT_ARENA_DEFAULT_BLOCK_SIZE : aligned_size;
}

void rt_arena_reset(RtArena *arena) {
    RtArenaBlock *block;
    if (arena == 0) return;
    block = arena->blocks;
    arena->current = block;
    arena->unvisited = block ? block->next : 0;
    arena->largest_gap = 0;
    if (block) block->used = 0;
}

void rt_arena_destroy(RtArena *arena) {
    RtArenaBlock *block;
    if (arena == 0) return;
    block = arena->blocks;
    while (block != 0) {
        RtArenaBlock *next = block->next;
        (void)platform_free_pages(block, block->mapping_size);
        block = next;
    }
    arena->blocks = 0;
    arena->current = 0;
    arena->unvisited = 0;
    arena->largest_gap = 0;
}

static RtArenaBlock *rt_arena_new_block(size_t payload_size) {
    size_t total_size;
    size_t mapping_size;
    RtArenaBlock *block;

    if (payload_size > ((size_t)-1) - sizeof(RtArenaBlock)) return 0;
    total_size = sizeof(RtArenaBlock) + payload_size;
    mapping_size = rt_page_align(total_size);
    if (mapping_size < total_size) return 0;
    block = (RtArenaBlock *)platform_allocate_pages(mapping_size);
    if (block == 0) return 0;
    block->next = 0;
    block->used = 0U;
    block->size = mapping_size - sizeof(RtArenaBlock);
    block->mapping_size = mapping_size;
    return block;
}

static void *rt_arena_bump(RtArenaBlock *block, size_t size) {
    size_t offset = block->used;
    block->used += size;
    return block->data + offset;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void *rt_arena_advance(RtArena *arena, size_t size) {
    RtArenaBlock *block;
    if (arena->current) {
        size_t gap = arena->current->size - arena->current->used;
        if (gap > arena->largest_gap) arena->largest_gap = gap;
    }
    /* Reusing a tail must never move the first-unvisited boundary back. */
    if (size <= arena->largest_gap) {
        size_t largest = 0;
        for (block = arena->blocks; block != arena->unvisited; block = block->next) {
            size_t gap = block->size - block->used;
            if (gap >= size) {
                arena->current = block;
                return rt_arena_bump(block, size);
            }
            if (gap > largest) largest = gap;
        }
        arena->largest_gap = largest;
    }
    /* Rewind each retained block exactly once, on its first visit. */
    while ((block = arena->unvisited) != 0) {
        arena->unvisited = block->next;
        block->used = 0;
        if (block->size >= size) break;
        if (block->size > arena->largest_gap) arena->largest_gap = block->size;
    }
    if (block == 0) {
        size_t payload_size = size > arena->default_block_size ? size : arena->default_block_size;
        RtArenaBlock *next = rt_arena_new_block(payload_size);
        if (next == 0) {
            return 0;
        }
        next->next = arena->blocks;
        arena->blocks = next;
        block = next;
    }

    arena->current = block;
    return rt_arena_bump(block, size);
}

void *rt_arena_alloc(RtArena *arena, size_t size) {
    if (!arena || !size) return 0;
    size = rt_align_up(size, RT_ALIGN);
    if (!size) return 0;
    RtArenaBlock *block = arena->current;
    if (!block || size > block->size - block->used) return rt_arena_advance(arena, size);
    return rt_arena_bump(block, size);
}

void *rt_arena_alloc_array(RtArena *arena, size_t count, size_t item_size) {
    size_t size;
    if (rt_mul_overflow(count, item_size, &size)) return 0;
    return rt_arena_alloc(arena, size);
}

static void rt_sort_swap(unsigned char *left, unsigned char *right, size_t item_size) {
    if (left == right) return;
#if defined(__GNUC__) || defined(__clang__)
    typedef uint32_t Word32 __attribute__((__aligned__(1), __may_alias__));
    if (item_size == sizeof(Word32)) {
        Word32 tmp = *(Word32 *)left;
        *(Word32 *)left = *(Word32 *)right;
        *(Word32 *)right = tmp;
        return;
    }
#endif
    while (item_size >= sizeof(RtWord)) {
        RtWord tmp = *(RtWord *)left;
        *(RtWord *)left = *(RtWord *)right;
        *(RtWord *)right = tmp;
        left += sizeof(RtWord);
        right += sizeof(RtWord);
        item_size -= sizeof(RtWord);
    }
    size_t index;
    for (index = 0U; index < item_size; ++index) {
        unsigned char temp = left[index];
        left[index] = right[index];
        right[index] = temp;
    }
}

static void rt_sort_sift_down(unsigned char *base, size_t start, size_t end, size_t item_size, int (*compare)(const void *, const void *)) {
    size_t root = start;
    while (root * 2U + 1U <= end) {
        size_t child = root * 2U + 1U;
        size_t swap_index = root;
        if (compare(base + swap_index * item_size, base + child * item_size) < 0) swap_index = child;
        if (child + 1U <= end && compare(base + swap_index * item_size, base + (child + 1U) * item_size) < 0) swap_index = child + 1U;
        if (swap_index == root) return;
        rt_sort_swap(base + root * item_size, base + swap_index * item_size, item_size);
        root = swap_index;
    }
}

static void rt_heap_sort(unsigned char *base, size_t count, size_t item_size, int (*compare)(const void *, const void *)) {
    size_t start;
    size_t end;
    start = (count - 2U) / 2U + 1U;
    while (start > 0U) {
        start -= 1U;
        rt_sort_sift_down(base, start, count - 1U, item_size, compare);
    }
    end = count - 1U;
    while (end > 0U) {
        rt_sort_swap(base, base + end * item_size, item_size);
        end -= 1U;
        rt_sort_sift_down(base, 0U, end, item_size, compare);
    }
}

static void rt_partition_sort(unsigned char *base, size_t n, size_t size, int (*cmp)(const void *, const void *),
                              size_t depth) {
    while (n > 12) {
        if (!depth--) {
            rt_heap_sort(base, n, size, cmp);
            return;
        }
        unsigned char *middle = base + (n / 2) * size, *last = base + (n - 1) * size;
        if (cmp(base, last) > 0) rt_sort_swap(base, last, size);
        if (cmp(middle, last) > 0) rt_sort_swap(middle, last, size);
        if (cmp(base, middle) < 0) rt_sort_swap(base, middle, size);

        /* Keep the median pivot at index zero. Equal keys need no more work. */
        size_t less = 0, i = 1, greater = n;
        while (i < greater) {
            int order = cmp(base + i * size, base);
            if (order > 0) {
                /* Skip keys already on the right instead of swapping them back through i. */
                do {
                    if (--greater == i) break;
                    order = cmp(base + greater * size, base);
                } while (order > 0);
                if (greater == i) break;
                rt_sort_swap(base + i * size, base + greater * size, size);
            }
            if (order < 0 && ++less != i) rt_sort_swap(base + less * size, base + i * size, size);
            ++i;
        }
        rt_sort_swap(base, base + less * size, size);
        /* Only recurse into the smaller side to bound stack use. */
        if (less < n - greater) {
            rt_partition_sort(base, less, size, cmp, depth);
            base += greater * size;
            n -= greater;
        } else {
            rt_partition_sort(base + greater * size, n - greater, size, cmp, depth);
            n = less;
        }
    }
    for (size_t i = 1; i < n; ++i) {
        unsigned char *p = base + i * size;
        while (p != base && cmp(p - size, p) > 0) {
            rt_sort_swap(p - size, p, size);
            p -= size;
        }
    }
}

void rt_sort(void *ptr, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    unsigned char *base = ptr;
    if (!base || n < 2 || !size || !cmp || n > (size_t)-1 / size) return;
    unsigned char *p = base + size, *last = base + (n - 1) * size;
    int descending = cmp(base, p) > 0;
    while (p != last && (cmp(p, p + size) > 0) == descending) p += size;
    if (p == last) {
        if (descending)
            for (size_t i = 0; i < n / 2; ++i) rt_sort_swap(base + i * size, base + (n - 1 - i) * size, size);
        return;
    }
    size_t depth = 0;
    for (size_t i = n; i > 1; i >>= 1) depth += 2;
    rt_partition_sort(base, n, size, cmp, depth);
}

static int rt_compare_names(const void *a, const void *b) {
    return rt_strcmp(*(char *const *)a, *(char *const *)b);
}

void rt_sort_strings(char **names, size_t count) {
    if (!names || count < 2U || count > (size_t)-1 / sizeof(*names)) return;
    if (count < 16U || (count < 128U && rt_strncmp(names[0], names[1], 16U))) {
        rt_sort(names, count, sizeof(*names), rt_compare_names);
        return;
    }
    size_t i = 1;
    while (i < count && rt_strcmp(names[i - 1U], names[i]) <= 0) ++i;
    if (i == count) return;

    /* Skip only a prefix verified across every name, including shorter
       strings. Bucket zero holds strings ending exactly at that prefix. */
    size_t common = 0;
    while (names[0][common] && names[0][common] == names[1][common]) ++common;
    for (i = 2; common && i < count; ++i) {
        if (rt_strncmp(names[0], names[i], common)) {
            size_t j = 0;
            while (j < common && names[0][j] == names[i][j]) ++j;
            common = j;
        }
    }
    if (count < 128U) {
        if (common) for (i = 0; i < count; ++i) names[i] += common;
        rt_sort(names, count, sizeof(*names), rt_compare_names);
        if (common) for (i = 0; i < count; ++i) names[i] -= common;
        return;
    }
    char **scratch = rt_malloc_array(count, sizeof(*scratch));
    if (!scratch) {
        rt_sort(names, count, sizeof(*names), rt_compare_names);
        return;
    }
    size_t ends[256] = {0};
    for (i = 0; i < count; ++i) ++ends[(unsigned char)names[i][common]];
    size_t sum = 0;
    for (i = 0; i < 256; ++i) {
        size_t n = ends[i];
        ends[i] = sum;
        sum += n;
    }
    for (i = 0; i < count; ++i) {
        unsigned char c = (unsigned char)names[i][common];
        scratch[ends[c]++] = names[i] + common + (c != 0);
    }
    for (i = 1; i < 256; ++i) {
        size_t n = ends[i] - ends[i - 1];
        if (n > 1) rt_sort(scratch + ends[i - 1], n, sizeof(*scratch), rt_compare_names);
    }
    for (i = 0; i < count; ++i) names[i] = scratch[i] - common - (i >= ends[0]);
    rt_free(scratch);
}
