/* Host-only reference encoder; neither liblzma nor this probe is linked into expack. */
#include <lzma.h>
#include <stdio.h>

#define main expack_tool_main
#include "../../src/tools/expack.c"
#undef main

int expack_lzma1_decode(const unsigned char *src, size_t size, unsigned char *dst, size_t capacity);

static int measure(const char *path, lzma_filter *filters) {
    unsigned char *file = 0;
    unsigned char *encoded = 0;
    unsigned char *decoded = 0;
    size_t size;
    size_t capacity;
    size_t used = 0U;
    ExpackImage image = {0};
    ExpackInputFormat format;
    const char *error = 0;
    unsigned long long start;
    unsigned long long encode_ns;
    unsigned long long decode_ns;
    int status = 1;

    if (expack_load_file(path, &file, &size) != 0 ||
        expack_detect_input_format(file, size, &format, &error) != 0 ||
        format.kind != EXPACK_FORMAT_ELF64_X86_64 ||
        expack_make_exec_image(&format, file, size, &image) != 0) goto done;
    expack_x86_bcj_transform(image.data, image.size, 1);
    capacity = lzma_stream_buffer_bound(image.size);
    encoded = rt_malloc(capacity);
    decoded = rt_malloc(image.size);
    if (!encoded || !decoded) goto done;
    start = platform_get_monotonic_time_ns();
    if (lzma_raw_buffer_encode(filters, 0, image.data, image.size, encoded, &used, capacity) != LZMA_OK) goto done;
    encode_ns = platform_get_monotonic_time_ns() - start;
    start = platform_get_monotonic_time_ns();
    if (expack_lzma1_decode(encoded, used, decoded, image.size) != 0) goto done;
    decode_ns = platform_get_monotonic_time_ns() - start;
    if (memcmp(image.data, decoded, image.size) != 0 ||
        expack_lzma1_decode(encoded, used - 1U, decoded, image.size) == 0 ||
        expack_lzma1_decode(encoded, used, decoded, image.size - 1U) == 0) goto done;
    printf("%s,%zu,%zu,%llu,%llu\n", tool_base_name(path), size, used, encode_ns, decode_ns);
    status = 0;
done:
    if (status) fprintf(stderr, "LZMA1 input, encode or round-trip failure: %s\n", path);
    rt_free(decoded);
    rt_free(encoded);
    expack_release_exec_image(&image, file);
    rt_free(file);
    return status;
}

int main(int argc, char **argv) {
    lzma_options_lzma options;
    lzma_filter filters[] = {{LZMA_FILTER_LZMA1, &options}, {LZMA_VLI_UNKNOWN, 0}};
    if (argc < 2 || lzma_lzma_preset(&options, 6U)) {
        fprintf(stderr, "usage: expack-study ELF ...\n");
        return 1;
    }
    options.dict_size = 1U << 20;
    puts("tool,input_bytes,lzma1_bcj_rip_payload_bytes,encode_ns,decode_ns");
    for (int i = 1; i < argc; ++i) {
        if (measure(argv[i], filters) != 0) return 1;
    }
    return 0;
}
