#ifndef NEWOS_PLATFORM_LINUX_SAMPLING_H
#define NEWOS_PLATFORM_LINUX_SAMPLING_H

#include "common.h"

#define PERF_TYPE_SOFTWARE 1U
#define PERF_COUNT_SW_CPU_CLOCK 0ULL
#define PERF_SAMPLE_IP 1ULL
#define PERF_RECORD_LOST 2U
#define PERF_RECORD_SAMPLE 9U
#define PERF_EVENT_IOC_ENABLE 0x2400UL
#define PERF_EVENT_IOC_DISABLE 0x2401UL
#define PERF_EVENT_IOC_RESET 0x2403UL
#define PERF_ATTR_DISABLED (1ULL << 0)
#define PERF_ATTR_EXCLUDE_KERNEL (1ULL << 5)
#define PERF_ATTR_EXCLUDE_HV (1ULL << 6)

static void print_open_failure(long err) {
    char value[64];
    int fd;
    long bytes;

    rt_write_cstr(2, "perf: perf_event_open failed");
    if (err != 0) {
        rt_write_cstr(2, " errno=");
        rt_write_uint(2, (unsigned long long)err);
    }
    rt_write_char(2, '\n');
    if (err == 7) {
        rt_write_line(2, "perf: the kernel rejected the perf_event_attr layout or size");
        return;
    }
    if (err != 1 && err != 13) {
        return;
    }
    rt_write_line(2, "perf: Linux may restrict profiling through kernel.perf_event_paranoid");
    fd = platform_open_read("/proc/sys/kernel/perf_event_paranoid");
    if (fd >= 0) {
        bytes = platform_read(fd, value, sizeof(value) - 1U);
        platform_close(fd);
        if (bytes > 0) {
            value[bytes] = '\0';
            rt_trim_newline(value);
            rt_write_cstr(2, "perf: current perf_event_paranoid=");
            rt_write_line(2, value);
        }
    }
    rt_write_line(2, "perf: for user-space sampling, try: sudo sysctl kernel.perf_event_paranoid=1");
    rt_write_line(2, "perf: for broader kernel/hardware access, try: sudo sysctl kernel.perf_event_paranoid=0");
}

typedef struct {
    unsigned int type;
    unsigned int size;
    unsigned long long config;
    unsigned long long sample_period;
    unsigned long long sample_type;
    unsigned long long read_format;
    unsigned long long flags;
    unsigned int wakeup_events;
    unsigned int bp_type;
    unsigned long long config1;
} PerfEventAttr;

typedef struct {
    unsigned char reserved[1024];
    volatile unsigned long long data_head;
    volatile unsigned long long data_tail;
    unsigned long long data_offset;
    unsigned long long data_size;
} PerfMmapPage;

typedef struct {
    PerfMmapPage *meta;
    unsigned char *data;
    unsigned long long data_size;
} PerfRing;

static unsigned short ring_u16(const PerfRing *ring, unsigned long long offset) {
    unsigned long long index = offset & (ring->data_size - 1ULL);
    unsigned short value = 0U;
    unsigned int i;

    for (i = 0U; i < 2U; ++i) value |= (unsigned short)ring->data[(index + i) & (ring->data_size - 1ULL)] << (i * 8U);
    return value;
}

static unsigned int ring_u32(const PerfRing *ring, unsigned long long offset) {
    unsigned long long index = offset & (ring->data_size - 1ULL);
    unsigned int value = 0U;
    unsigned int i;

    for (i = 0U; i < 4U; ++i) value |= (unsigned int)ring->data[(index + i) & (ring->data_size - 1ULL)] << (i * 8U);
    return value;
}

static unsigned long long ring_u64(const PerfRing *ring, unsigned long long offset) {
    unsigned long long index = offset & (ring->data_size - 1ULL);
    unsigned long long value = 0ULL;
    unsigned int i;

    for (i = 0U; i < 8U; ++i) value |= (unsigned long long)ring->data[(index + i) & (ring->data_size - 1ULL)] << (i * 8U);
    return value;
}

static void consume_ring(PerfRing *ring, PlatformSampleFn sample, PlatformSamplingResult *result) {
    unsigned long long head = ring->meta->data_head;
    unsigned long long tail = ring->meta->data_tail;

    __sync_synchronize();
    if (head < tail) tail = head;
    if (head - tail > ring->data_size) {
        result->lost += (head - tail - ring->data_size) / 8ULL;
        tail = head - ring->data_size;
    }
    while (head - tail >= 8ULL) {
        unsigned int type = ring_u32(ring, tail);
        unsigned short size = ring_u16(ring, tail + 6ULL);

        if (size < 8U || (unsigned long long)size > ring->data_size || head - tail < (unsigned long long)size) break;
        if (type == PERF_RECORD_SAMPLE && size >= 16U) {
            unsigned long long ip = ring_u64(ring, tail + 8ULL);
            sample(ip);
        } else if (type == PERF_RECORD_LOST && size >= 24U) {
            result->lost += ring_u64(ring, tail + 16ULL);
        }
        tail += (unsigned long long)size;
    }
    __sync_synchronize();
    ring->meta->data_tail = tail;
}

static long perf_event_open(PerfEventAttr *attr, int pid) {
    return linux_syscall5(LINUX_SYS_PERF_EVENT_OPEN, (long)attr, (long)pid, -1L, -1L, 0L);
}

static int platform_sample_process(char **cmd_argv, unsigned long long freq, unsigned int ring_pages,
                                   int include_kernel, PlatformSampleFn sample, PlatformSamplingResult *result) {
    size_t page_size = platform_page_size();
    PerfEventAttr attr;
    PerfRing ring;
    unsigned long long mmap_size;
    unsigned long long start_ns;
    unsigned long long end_ns;
    long fd;
    long mapped;
    int pid;
    int exit_status = 0;
    int finished = 0;
    int poll_fds[1];
    size_t ready_index;

    if (platform_spawn_process(cmd_argv, -1, -1, 0, 0, 0, &pid) != 0) {
        tool_write_error("perf", "failed to execute ", cmd_argv[0]);
        return 127;
    }
    rt_memset(&attr, 0, sizeof(attr));
    attr.type = PERF_TYPE_SOFTWARE;
    attr.size = (unsigned int)sizeof(attr);
    attr.config = PERF_COUNT_SW_CPU_CLOCK;
    attr.sample_period = 1000000000ULL / freq;
    if (attr.sample_period == 0ULL) attr.sample_period = 1ULL;
    attr.sample_type = PERF_SAMPLE_IP;
    attr.flags = PERF_ATTR_DISABLED | PERF_ATTR_EXCLUDE_HV;
    if (!include_kernel) attr.flags |= PERF_ATTR_EXCLUDE_KERNEL;
    attr.wakeup_events = 1U;
    fd = perf_event_open(&attr, pid);
    if (fd < 0) {
        int ignored_status = 0;
        print_open_failure(-fd);
        (void)platform_wait_process_timeout(pid, 0ULL, 1000ULL, LINUX_SIGTERM, 1, &ignored_status);
        return 125;
    }
    mmap_size = ((unsigned long long)ring_pages + 1ULL) * page_size;
    mapped = linux_syscall6(LINUX_SYS_MMAP, 0L, (long)mmap_size, LINUX_PROT_READ | LINUX_PROT_WRITE, LINUX_MAP_SHARED, fd, 0L);
    if (mapped < 0) {
        long mmap_err = -mapped;
        platform_close((int)fd);
        (void)platform_wait_process_timeout(pid, 0ULL, 1000ULL, LINUX_SIGTERM, 1, &exit_status);
        rt_write_cstr(2, "perf: failed to mmap sample ring errno=");
        rt_write_uint(2, (unsigned long long)mmap_err);
        rt_write_char(2, '\n');
        return 125;
    }
    ring.meta = (PerfMmapPage *)mapped;
    ring.data_size = ring.meta->data_size != 0ULL ? ring.meta->data_size : (unsigned long long)ring_pages * page_size;
    ring.data = (unsigned char *)mapped + (ring.meta->data_offset != 0ULL ? ring.meta->data_offset : page_size);
    start_ns = platform_get_monotonic_time_ns();
    (void)linux_syscall3(LINUX_SYS_IOCTL, fd, PERF_EVENT_IOC_RESET, 0L);
    (void)linux_syscall3(LINUX_SYS_IOCTL, fd, PERF_EVENT_IOC_ENABLE, 0L);
    poll_fds[0] = (int)fd;
    while (!finished) {
        if (platform_poll_process_exit(pid, &finished, &exit_status) != 0) break;
        (void)platform_poll_fds(poll_fds, 1U, &ready_index, 50);
        consume_ring(&ring, sample, result);
    }
    (void)linux_syscall3(LINUX_SYS_IOCTL, fd, PERF_EVENT_IOC_DISABLE, 0L);
    consume_ring(&ring, sample, result);
    end_ns = platform_get_monotonic_time_ns();
    (void)linux_syscall2(LINUX_SYS_MUNMAP, mapped, (long)mmap_size);
    platform_close((int)fd);
    result->elapsed_ns = end_ns >= start_ns ? end_ns - start_ns : 0ULL;
    result->exit_status = exit_status;
    return 0;
}

#endif
