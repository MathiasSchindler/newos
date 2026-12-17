/* The hosted comparison uses liblzma as an independent oracle. */
#ifdef EXPACK_LZMA_REFERENCE
#include <lzma.h>
#endif
#include "lzma1.h"
#include "compression/crc32.h"

#define EXPACK_LZMA_EXTERNAL
#define main expack_tool_main
#include "../../src/tools/expack.c"
#undef main

static int check_decode(const unsigned char *encoded, size_t used, const unsigned char *expected,
                        size_t size, unsigned char *decoded, unsigned long long *elapsed) {
    unsigned long long start;
    rt_memset(decoded, 0, size);
    start = platform_get_monotonic_time_ns();
    if (expack_lzma1_decode(encoded, used, decoded, size) != 0) return -1;
    *elapsed = platform_get_monotonic_time_ns() - start;
    if (memcmp(expected, decoded, size) != 0 ||
        expack_lzma1_decode(encoded, used - 1U, decoded, size) == 0 ||
        (size && expack_lzma1_decode(encoded, used, decoded, size - 1U) == 0)) return -1;
    return 0;
}

#ifdef EXPACK_LZMA_REFERENCE
static lzma_options_lzma options;
static lzma_filter filters[] = {{LZMA_FILTER_LZMA1, &options}, {LZMA_VLI_UNKNOWN, 0}};
#endif

static int field(unsigned long long value) {
    return rt_write_char(1, ',') || rt_write_uint(1, value);
}

static int measure(const char *path) {
    unsigned char *file = 0;
    unsigned char *encoded = 0;
    unsigned char *decoded = 0;
    size_t size;
    size_t capacity;
    ExpackImage image = {0};
    const char *error = 0;
    unsigned long long start;
    unsigned long long project_encode_ns;
    unsigned long long project_decode_ns;
    size_t project_size;
#ifdef EXPACK_LZMA_REFERENCE
    unsigned long long encode_ns;
    unsigned long long decode_ns;
    size_t used = 0U;
    size_t consumed = 0U;
    size_t produced = 0U;
#endif
    const char *stage = "read or preprocess";
    int status = 1;

    if (expack_load_file(path, &file, &size) != 0 ||
        expack_validate_elf64_x86_64(file, size, &error) != 0 ||
        expack_make_elf_exec_image(file, size, &image) != 0) goto done;
    expack_x86_bcj_transform(image.data, image.size, 1);
    stage = "allocate";
    capacity = expack_lzma1_capacity(image.size);
    if (!capacity) goto done;
    encoded = rt_malloc(capacity);
    decoded = rt_malloc(image.size + 1U);
    if (!encoded || !decoded) goto done;
#ifdef EXPACK_LZMA_REFERENCE
    stage = "reference encode";
    start = platform_get_monotonic_time_ns();
    if (lzma_raw_buffer_encode(filters, 0, image.data, image.size, encoded, &used, capacity) != LZMA_OK) goto done;
    encode_ns = platform_get_monotonic_time_ns() - start;
    stage = "project decode of reference stream";
    if (check_decode(encoded, used, image.data, image.size, decoded, &decode_ns) != 0) goto done;
#endif
    stage = "project encode";
    start = platform_get_monotonic_time_ns();
    if (expack_lzma1_encode(image.data, image.size, encoded, capacity, &project_size) != 0) goto done;
    project_encode_ns = platform_get_monotonic_time_ns() - start;
    stage = "project round trip";
    if (check_decode(encoded, project_size, image.data, image.size, decoded, &project_decode_ns) != 0) goto done;
#ifdef EXPACK_LZMA_REFERENCE
    stage = "reference decode of project stream";
    rt_memset(decoded, 0, image.size);
    if (lzma_raw_buffer_decode(filters, 0, encoded, &consumed, project_size,
                               decoded, &produced, image.size + 1U) != LZMA_OK ||
        consumed != project_size || produced != image.size || memcmp(decoded, image.data, image.size) != 0) goto done;
#endif
    stage = "CSV output";
    if (rt_write_cstr(1, tool_base_name(path)) || field(size) || field(image.size)) goto done;
#ifdef EXPACK_LZMA_REFERENCE
    if (field(used) || field(encode_ns) || field(decode_ns)) goto done;
#endif
    if (field(project_size) || field(project_encode_ns) || field(project_decode_ns) ||
        field(compression_crc32(encoded, project_size)) || field(EXPACK_LZMA_PB) || rt_write_char(1, '\n')) goto done;
    status = 0;
done:
    if (status) {
        rt_write_cstr(2, "LZMA1: ");
        rt_write_cstr(2, error ? error : stage);
        rt_write_cstr(2, " failed: ");
        rt_write_line(2, path);
    }
    rt_free(decoded);
    rt_free(encoded);
    expack_release_exec_image(&image, file);
    rt_free(file);
    return status;
}

int main(int argc, char **argv) {
    int i;
    if (argc < 2) {
        rt_write_line(2, "usage: expack-study ELF ...");
        return 1;
    }
#ifdef EXPACK_LZMA_REFERENCE
    if (lzma_lzma_preset(&options, 6U)) {
        rt_write_line(2, "LZMA1: cannot configure reference encoder");
        return 1;
    }
    options.dict_size = LZMA1_DICTIONARY;
    options.pb = EXPACK_LZMA_PB;
#endif
    if (rt_write_cstr(1, "tool,input_bytes,image_bytes,") != 0) return 1;
#ifdef EXPACK_LZMA_REFERENCE
    if (rt_write_cstr(1, "reference_payload_bytes,reference_encode_ns,project_decode_reference_ns,") != 0) return 1;
#endif
    if (rt_write_line(1, "project_payload_bytes,project_encode_ns,project_decode_ns,project_crc32,pb") != 0) return 1;
    for (i = 1; i < argc; ++i) {
        if (measure(argv[i]) != 0) return 1;
    }
    return 0;
}
