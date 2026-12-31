#ifndef NEWOS_PLATFORM_RUSAGE_H
#define NEWOS_PLATFORM_RUSAGE_H

#include "platform.h"
#include <sys/resource.h>

static inline unsigned long long usage_time_ns(const struct timeval *value) {
    return (unsigned long long)value->tv_sec * 1000000000ULL + (unsigned long long)value->tv_usec * 1000ULL;
}

static inline void usage_from_rusage(PlatformProcessUsage *out, const struct rusage *usage) {
    out->user_time_ns = usage_time_ns(&usage->ru_utime);
    out->system_time_ns = usage_time_ns(&usage->ru_stime);
    out->minor_faults = usage->ru_minflt > 0 ? (unsigned long long)usage->ru_minflt : 0;
    out->major_faults = usage->ru_majflt > 0 ? (unsigned long long)usage->ru_majflt : 0;
    out->voluntary_context_switches = usage->ru_nvcsw > 0 ? (unsigned long long)usage->ru_nvcsw : 0;
    out->involuntary_context_switches = usage->ru_nivcsw > 0 ? (unsigned long long)usage->ru_nivcsw : 0;
    out->migrations = 0;
    out->peak_rss_kb = usage->ru_maxrss > 0 ? (unsigned long long)usage->ru_maxrss : 0;
#if defined(__APPLE__)
    out->peak_rss_kb /= 1024U;
#endif
}

#endif
