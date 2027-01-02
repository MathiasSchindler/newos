#ifndef NEWOS_PLATFORM_COMMON_SAMPLING_H
#define NEWOS_PLATFORM_COMMON_SAMPLING_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef void (*PlatformSampleFn)(unsigned long long address);
typedef struct {
    unsigned long long elapsed_ns;
    unsigned long long lost;
    int exit_status;
} PlatformSamplingResult;

#if defined(__linux__)
#include "../linux/sampling.h"
static inline int platform_sampling_available(void) { return 1; }
#else
static inline int platform_sampling_available(void) { return 0; }
static inline int platform_sample_process(char **argv, unsigned long long frequency, unsigned int pages,
                                          int kernel, PlatformSampleFn sample, PlatformSamplingResult *result) {
    (void)argv;
    (void)frequency;
    (void)pages;
    (void)kernel;
    (void)sample;
    (void)result;
    return 125;
}
#endif

#endif
