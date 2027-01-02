#ifndef NEWOS_PLATFORM_COMMON_ALLOCATOR_LOCK_H
#define NEWOS_PLATFORM_COMMON_ALLOCATOR_LOCK_H

#include "platform.h"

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

#endif
