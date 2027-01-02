#ifndef NEWOS_COMPRESSION_ZLIB_H
#define NEWOS_COMPRESSION_ZLIB_H

#include <stddef.h>

size_t compression_zlib_store_bound(size_t input_size);
unsigned int compression_zlib_reverse_bits(unsigned int value, unsigned int count);
int compression_zlib_store(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out);
size_t compression_zlib_fixed_rle_bound(size_t input_size);
int compression_zlib_fixed_rle(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out);
size_t compression_zlib_fixed_lz77_bound(size_t input_size);
int compression_zlib_fixed_lz77(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out);
size_t compression_zlib_deflate_bound(size_t input_size);
int compression_zlib_deflate_level(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out, int level);
int compression_zlib_inflate(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out);
int compression_zlib_inflate_consumed(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out, size_t *input_consumed_out);
int compression_deflate_inflate_raw(const unsigned char *input, size_t input_size, unsigned char *output, size_t output_capacity, size_t *output_size_out);
typedef int (*CompressionStreamRead)(void *context, unsigned char *buffer, size_t capacity);
typedef int (*CompressionStreamWrite)(void *context, const unsigned char *buffer, size_t size);
typedef struct {
    const unsigned char *data;
    size_t size, byte_offset;
    unsigned long long bit_buffer;
    unsigned int bit_count;
    CompressionStreamRead read_input;
    void *input_context;
    unsigned char stream_buffer[4096];
    size_t input_remaining, bytes_read;
    int eof;
} CompressionDeflateReader;

void compression_deflate_reader_init(CompressionDeflateReader *reader, CompressionStreamRead read_input, void *context);
/* Returns a byte, -1 at EOF or -2 on read failure. */
int compression_deflate_read_byte(CompressionDeflateReader *reader);
int compression_deflate_inflate_member(CompressionDeflateReader *reader, CompressionStreamWrite write_output,
                                      void *context, size_t output_limit, size_t *output_size_out);
#define COMPRESSION_DEFLATE_WINDOW 32768U
typedef struct CompressionDeflateEncoder CompressionDeflateEncoder;
CompressionDeflateEncoder *compression_deflate_encoder_create(void);
void compression_deflate_encoder_free(CompressionDeflateEncoder *encoder);
/* The first history bytes precede the new chunk and are not emitted again. */
int compression_deflate_encode_block(CompressionDeflateEncoder *encoder, const unsigned char *input, size_t history, size_t input_size, unsigned char *output,
                                    size_t capacity, size_t *size_out, int level, int final_block);
int compression_deflate_inflate_raw_stream(CompressionStreamRead read_input, void *input_context,
                                           CompressionStreamWrite write_output, void *output_context,
                                           size_t input_size, size_t output_limit, size_t *output_size_out);

#endif
