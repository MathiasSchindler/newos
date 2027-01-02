#include "tool_gzip.h"

static int compress_stream(int input_fd, int output_fd, int level) {
    static const unsigned char header[] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    enum { BLOCK_SIZE = 65535, WINDOW = COMPRESSION_DEFLATE_WINDOW };
    static unsigned char input[WINDOW + BLOCK_SIZE], output[BLOCK_SIZE + 5];
    size_t history = 0;
    unsigned char trailer[8];
    unsigned int crc = 0xffffffffU, size = 0;
    int final = 0;

    CompressionDeflateEncoder *encoder = compression_deflate_encoder_create();
    if (!encoder) return -1;
    if (rt_write_all(output_fd, header, sizeof(header))) goto failed;
    while (!final) {
        size_t used = 0, encoded;
        while (used < BLOCK_SIZE) {
            long n = platform_read(input_fd, input + history + used, BLOCK_SIZE - used);
            if (n < 0) goto failed;
            if (!n) {
                final = 1;
                break;
            }
            used += (size_t)n;
        }
        crc = archive_crc32_update(crc, input + history, used);
        size += (unsigned int)used;
        if (compression_deflate_encode_block(encoder, input, history, used, output, sizeof(output), &encoded, level, final) ||
            rt_write_all(output_fd, output, encoded)) goto failed;
        if (!final) {
            memmove(input, input + history + used - WINDOW, WINDOW);
            history = WINDOW;
        }
    }
    compression_deflate_encoder_free(encoder);
    archive_store_u32_le(trailer, archive_crc32_finish(crc));
    archive_store_u32_le(trailer + 4, size);
    return rt_write_all(output_fd, trailer, sizeof(trailer));
failed:
    compression_deflate_encoder_free(encoder);
    return -1;
}

int main(int argc, char **argv) {
    return tool_gzip_main(argc, argv, compress_stream);
}
