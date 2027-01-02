#ifndef NEWOS_PLATFORM_MACOS_TRACE_REPLAY_H
#define NEWOS_PLATFORM_MACOS_TRACE_REPLAY_H

#include "platform.h"
#include "trace.h"

static int platform_trace_replay(const char *path, PlatformSyscallTraceCallback callback, void *context) {
    int fd;

    if (path == 0) return -1;
    fd = platform_open_read(path);
    if (fd < 0) return -1;
    for (;;) {
        MacosStraceRecord record;
        PlatformSyscallEvent event;
        char *cursor = (char *)&record;
        size_t remaining = sizeof(record);
        int got_any = 0;
        size_t decoded_index;

        while (remaining > 0U) {
            long amount = platform_read(fd, cursor, remaining);
            if (amount == 0) {
                (void)platform_close(fd);
                return got_any ? -1 : 0;
            }
            if (amount < 0) {
                (void)platform_close(fd);
                return -1;
            }
            got_any = 1;
            cursor += (size_t)amount;
            remaining -= (size_t)amount;
        }
        if (record.magic != MACOS_STRACE_RECORD_MAGIC) {
            (void)platform_close(fd);
            return -1;
        }
        rt_memset(&event, 0, sizeof(event));
        event.entering = record.entering != 0U;
        event.pid = record.pid;
        event.timestamp_ns = record.timestamp_ns;
        event.duration_ns = record.duration_ns;
        event.decoded_arg = record.decoded_arg;
        event.decoded_kind = record.decoded_kind;
        event.decoded_length = record.decoded_length;
        event.decoded_truncated = record.decoded_truncated;
        event.number = record.number;
        event.args[0] = record.args[0];
        event.args[1] = record.args[1];
        event.args[2] = record.args[2];
        event.args[3] = record.args[3];
        event.args[4] = record.args[4];
        event.args[5] = record.args[5];
        event.result = record.result;
        for (decoded_index = 0U; decoded_index < sizeof(event.decoded); ++decoded_index) {
            event.decoded[decoded_index] = record.decoded[decoded_index];
        }
        if (callback(&event, context) != 0) {
            (void)platform_close(fd);
            return -1;
        }
    }
}

#endif
