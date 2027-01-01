#include "tool_gzip.h"

static int compress_stream(int input_fd, int output_fd, int level) {
    static const unsigned char header[] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    static unsigned char input[65535], output[65535 + 5];
    unsigned char trailer[8];
    unsigned int crc = 0xffffffffU, size = 0;
    int final = 0;

    if (rt_write_all(output_fd, header, sizeof(header))) return -1;
    while (!final) {
        size_t used = 0, encoded;
        while (used < sizeof(input)) {
            long n = platform_read(input_fd, input + used, sizeof(input) - used);
            if (n < 0) return -1;
            if (!n) {
                final = 1;
                break;
            }
            used += (size_t)n;
        }
        crc = archive_crc32_update(crc, input, used);
        size += (unsigned int)used;
        if (compression_deflate_encode_block(input, used, output, sizeof(output), &encoded, level, final) ||
            rt_write_all(output_fd, output, encoded)) return -1;
    }
    archive_store_u32_le(trailer, archive_crc32_finish(crc));
    archive_store_u32_le(trailer + 4, size);
    return rt_write_all(output_fd, trailer, sizeof(trailer));
}

int main(int argc, char **argv) {
    return tool_gzip_main(argc, argv, compress_stream);
}
