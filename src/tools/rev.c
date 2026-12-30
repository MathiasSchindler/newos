#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

static void reverse_bytes(unsigned char *data, size_t length) {
    for (size_t i = 0; i < length / 2U; ++i) {
        unsigned char tmp = data[i];
        data[i] = data[length - i - 1U];
        data[length - i - 1U] = tmp;
    }
}

/* Reverse each multi-byte unit first. The final reversal then restores its
   internal byte order without a backwards scan or a cluster index. */
static int reverse_record(unsigned char *data, size_t length, int complex) {
    for (size_t i = 0; complex && i < length;) {
        if (data[i] < 128U && data[i] != '\033' &&
            (i + 1U == length || (data[i + 1U] < 128U && !(data[i] == '\r' && data[i + 1U] == '\n')))) {
            ++i;
            continue;
        }
        RtGraphemeCluster cluster;
        if (rt_text_next_cluster((const char *)data, length, i, 1U, &cluster) || cluster.end <= i) return -1;
        reverse_bytes(data + i, cluster.end - i);
        i = cluster.end;
    }
    reverse_bytes(data, length);
    return 0;
}

static int rev_stream(int fd, const char *path, unsigned char delimiter, ToolByteBuffer *input) {
    int complex = 0;
    input->size = 0;
    for (;;) {
        if (tool_byte_buffer_reserve_extra(input, 65536U)) {
            tool_write_error("rev", "cannot grow record buffer", 0);
            return 1;
        }
        unsigned char *data = input->data;
        long bytes = platform_read(fd, data + input->size, 65536U);
        if (bytes < 0) {
            tool_write_error("rev", "read error on ", path);
            return 1;
        }
        size_t start = 0, end = input->size + (size_t)bytes;
        for (size_t i = input->size; i < end; ++i) {
            unsigned char ch = data[i];
            if (ch != delimiter) {
                complex |= ch >= 128U || ch == '\033' || (!delimiter && ch == '\r');
                continue;
            }
            if (reverse_record(data + start, i - start, complex)) goto invalid;
            complex = 0;
            start = i + 1U;
        }
        if (!bytes) {
            if (reverse_record(data, end, complex)) goto invalid;
            return rt_write_all(1, data, end);
        }
        /* Publish complete records together before waiting for more input. */
        if (start && rt_write_all(1, data, start)) return -1;
        input->size = end - start;
        if (start && input->size) memmove(data, data + start, input->size);
    }
invalid:
    tool_write_error("rev", "cannot split record in ", path);
    return 1;
}

int main(int argc, char **argv) {
    char delimiter = '\n';
    int i = 1, status = 0;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "-0") || !rt_strcmp(arg, "--zero-terminated")) delimiter = 0;
        else {
            tool_write_usage("rev", "[-0] [FILE ...]");
            return rt_strcmp(arg, "--help") != 0;
        }
    }
    ToolByteBuffer record = {0};
    do {
        const char *path = i < argc ? argv[i++] : "-";
        int fd, close_input;
        if (tool_open_input(path, &fd, &close_input)) {
            tool_write_error("rev", "cannot open ", path);
            status = 1;
            continue;
        }
        int rc = rev_stream(fd, path, delimiter, &record);
        tool_close_input(fd, close_input);
        if (rc) status = rc;
    } while (status >= 0 && i < argc);
    tool_byte_buffer_free(&record);
    if (status < 0) {
        tool_write_error("rev", "write error", 0);
        return 1;
    }
    return status;
}
