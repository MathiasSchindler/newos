#ifndef NEWOS_TOOL_GZIP_H
#define NEWOS_TOOL_GZIP_H

#include "archive_util.h"
#include "compression/zlib.h"
#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef int (*GzipEncoder)(int input_fd, int output_fd, int level);

typedef struct {
    int fd;
    unsigned int crc;
} GzipOutput;

static int gzip_read(void *context, unsigned char *data, size_t capacity) {
    return (int)platform_read(*(int *)context, data, capacity);
}

static int gzip_write(void *context, const unsigned char *data, size_t size) {
    GzipOutput *out = context;
    out->crc = archive_crc32_update(out->crc, data, size);
    return rt_write_all(out->fd, data, size);
}

static int gzip_read_header_bytes(CompressionDeflateReader *reader, unsigned int *crc,
                                  unsigned char *buffer, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        int byte = compression_deflate_read_byte(reader);
        if (byte < 0) return -1;
        buffer[i] = (unsigned char)byte;
    }
    if (crc) *crc = archive_crc32_update(*crc, buffer, length);
    return 0;
}

static int gzip_header(CompressionDeflateReader *reader, int first) {
    unsigned char header[10];
    unsigned int crc = 0xffffffffU;
    if (first != 0x1f) return -1;
    header[0] = (unsigned char)first;
    if (gzip_read_header_bytes(reader, 0, header + 1, 9) || header[1] != 0x8b ||
        header[2] != 8 || (header[3] & 0xe0U)) return -1;
    unsigned int flags = header[3];
    crc = archive_crc32_update(crc, header, sizeof(header));
    if (flags & 4U) {
        unsigned char extra[256];
        if (gzip_read_header_bytes(reader, &crc, extra, 2)) return -1;
        size_t left = archive_read_u16_le(extra);
        while (left) {
            size_t n = left < sizeof(extra) ? left : sizeof(extra);
            if (gzip_read_header_bytes(reader, &crc, extra, n)) return -1;
            left -= n;
        }
    }
    for (unsigned int flag = 8; flag <= 16; flag *= 2) {
        if (flags & flag) {
            unsigned char byte;
            do {
                if (gzip_read_header_bytes(reader, &crc, &byte, 1)) return -1;
            } while (byte);
        }
    }
    if (flags & 2U) {
        unsigned char check[2];
        if (gzip_read_header_bytes(reader, 0, check, 2) ||
            archive_read_u16_le(check) != (archive_crc32_finish(crc) & 0xffffU)) return -1;
    }
    return 0;
}

static int gzip_decode(int input_fd, int output_fd, const char *name) {
    CompressionDeflateReader reader;
    compression_deflate_reader_init(&reader, gzip_read, &input_fd);
    int first = compression_deflate_read_byte(&reader);
    do {
        unsigned char trailer[8];
        size_t size;
        GzipOutput out = {output_fd, 0xffffffffU};
        if (gzip_header(&reader, first)) {
            tool_write_error(name, "invalid gzip header", 0);
            return -1;
        }
        if (compression_deflate_inflate_member(&reader, gzip_write, &out, (size_t)-1, &size)) {
            tool_write_error(name, "invalid DEFLATE stream or I/O error", 0);
            return -1;
        }
        if (gzip_read_header_bytes(&reader, 0, trailer, sizeof(trailer)) ||
            archive_read_u32_le(trailer) != archive_crc32_finish(out.crc) ||
            archive_read_u32_le(trailer + 4) != (unsigned int)size) {
            tool_write_error(name, "CRC or size check failed", 0);
            return -1;
        }
        first = compression_deflate_read_byte(&reader);
    } while (first != -1);
    return 0;
}

typedef struct {
    const char *name;
    GzipEncoder encode;
    int level, to_stdout, force, keep;
} GzipOptions;

static int gzip_path(const char *path, const GzipOptions *options) {
    char dest[1024];
    int input, close_input, output = 1;
    int create = !options->to_stdout && !tool_path_is_dash(path);
    if (tool_open_input(path, &input, &close_input)) {
        tool_write_error(options->name, "cannot open ", path);
        return 1;
    }
    if (create) {
        int rc = options->encode ? tool_path_append_suffix(path, ".gz", dest, sizeof(dest))
                                 : tool_path_replace_suffix_or_append(path, ".gz", ".out", dest, sizeof(dest));
        if (rc || (options->force && tool_paths_equal(path, dest))) {
            tool_write_error(options->name, "invalid output path for ", path);
            goto failed;
        }
        if (!options->force && tool_path_exists(dest)) {
            tool_write_error(options->name, "output already exists (use -f): ", dest);
            goto failed;
        }
        output = platform_open_write(dest, 0644U);
        if (output < 0) {
            tool_write_error(options->name, "cannot open ", dest);
            goto failed;
        }
    }
    int status = options->encode ? options->encode(input, output, options->level)
                                 : gzip_decode(input, output, options->name);
    tool_close_input(input, close_input);
    if (status && options->encode) tool_write_error(options->name, "compression failed: ", path);
    if (create) {
        if (platform_close(output)) {
            tool_write_error(options->name, "cannot close ", dest);
            status = 1;
        }
        if (status) (void)platform_remove_file(dest);
        else if (!options->keep && platform_remove_file(path)) {
            tool_write_error(options->name, "cannot remove ", path);
            return 1;
        }
    }
    return status != 0;
failed:
    tool_close_input(input, close_input);
    return 1;
}

static int tool_gzip_main(int argc, char **argv, GzipEncoder encode) {
    GzipOptions options = {tool_base_name(argv[0]), encode, 6, 0, 0, 0};
    int files = 0, operands = 0, status = 0;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (operands || arg[0] != '-' || !arg[1]) {
            argv[++files] = argv[i];
            continue;
        }
        if (!rt_strcmp(arg, "--")) {
            operands = 1;
            continue;
        }
        if (!rt_strcmp(arg, "--help")) {
            tool_write_usage(options.name, encode ? "[-cdfk] [-1..-9] [file ...]" : "[-cfk] [file.gz ...]");
            return 0;
        }
        for (const char *flag = arg + 1; *flag; ++flag) {
            if (*flag == 'c') options.to_stdout = 1;
            else if (*flag == 'd') options.encode = 0;
            else if (*flag == 'f') options.force = 1;
            else if (*flag == 'k') options.keep = 1;
            else if (*flag >= '1' && *flag <= '9') options.level = *flag - '0';
            else {
                tool_write_error(options.name, "unsupported option ", arg);
                return 1;
            }
        }
    }
    if (!files) return gzip_path("-", &options);
    for (int i = 1; i <= files; ++i) status |= gzip_path(argv[i], &options);
    return status;
}

#endif
