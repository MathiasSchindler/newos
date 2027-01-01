#ifndef NEWOS_TOOL_CAT_H
#define NEWOS_TOOL_CAT_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define TOOL_CAT_BLOCK_SIZE 65536U

static int tool_cat_raw(int out, int count, char **paths, char *buffer) {
    int status = 0;
    for (int i = 0; i < (count ? count : 1); ++i) {
        const char *path = count ? paths[i] : "-";
        int fd, close;
        if (tool_open_input(path, &fd, &close)) {
            tool_write_error("cat", "cannot open ", path);
            status = 1;
            continue;
        }
        long n;
        while ((n = platform_read(fd, buffer, TOOL_CAT_BLOCK_SIZE)) > 0) {
            if (rt_write_all(out, buffer, (size_t)n)) {
                tool_close_input(fd, close);
                tool_write_error("cat", "write error", 0);
                return 1;
            }
        }
        tool_close_input(fd, close);
        if (n < 0) {
            tool_write_error("cat", "cannot read ", path);
            status = 1;
        }
    }
    return status;
}

#endif
