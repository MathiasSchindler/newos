#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/base64.h"

#define BASE64_BUFFER_SIZE 65536U
#define BASE64_SMALL_INPUT 4096U
#define BASE64_DEFAULT_WRAP 76U

static void print_usage(void) {
    tool_write_usage("base64", "[-d] [--strict] [-w COLS] [FILE]");
}

static int encode_fd(int fd, unsigned int wrap) {
    unsigned char input[BASE64_BUFFER_SIZE + 2U];
    unsigned char output[BASE64_BUFFER_SIZE];
    PlatformBase64EncodeTable table;
    const PlatformBase64EncodeTable *lookup = 0;
    size_t carry = 0U, used = 0U;
    unsigned int column = 0U;

    for (;;) {
        long bytes = platform_read(fd, input + carry, BASE64_BUFFER_SIZE);
        size_t n, i = 0U;
        if (bytes < 0) return -1;
        n = carry + (size_t)bytes;
        if (!lookup && n > BASE64_SMALL_INPUT) {
            platform_base64_init_encode_table(&table);
            lookup = &table;
        }
        while (i + 3U <= n || (bytes == 0 && i < n)) {
            size_t groups = (n - i) / 3U;
            size_t space;

            /* Reserve room for a split quartet (width one) and the final LF. */
            if (used + 9U > sizeof(output) && tool_output_flush_buffer(1, output, &used) != 0) return -1;
            space = (sizeof(output) - used - 1U) / 4U;
            if (groups > space) groups = space;
            if (wrap && groups > (wrap - column) / 4U) groups = (wrap - column) / 4U;
            if (groups) {
                platform_base64_encode_triplets(input + i, output + used, groups, lookup);
                i += groups * 3U;
                used += groups * 4U;
                if (wrap) {
                    column += (unsigned int)groups * 4U;
                    if (column == wrap) {
                        output[used++] = '\n';
                        column = 0U;
                    }
                }
            } else {
                unsigned char quad[4];
                unsigned int j;
                if (bytes == 0) {
                    input[n] = 0;
                    input[n + 1U] = 0;
                }
                platform_base64_encode_triplets(input + i, quad, 1U, 0);
                if (n - i < 3U) quad[3] = '=';
                if (n - i < 2U) quad[2] = '=';
                for (j = 0; j < 4U; ++j) {
                    output[used++] = quad[j];
                    if (wrap && ++column == wrap) {
                        output[used++] = '\n';
                        column = 0U;
                    }
                }
                i += 3U;
            }
        }
        if (bytes == 0) break;
        /* A short read may be the last data available until a pipe producer gets a reply. */
        if ((size_t)bytes < BASE64_BUFFER_SIZE && tool_output_flush_buffer(1, output, &used) != 0) return -1;
        carry = n - i;
        if (carry) input[0] = input[i];
        if (carry == 2U) input[1] = input[i + 1U];
    }
    if (column) output[used++] = '\n';
    return rt_write_all(1, output, used);
}

static int decode_fd(int fd, int strict) {
    unsigned char input[BASE64_BUFFER_SIZE];
    /* Up to three carried symbols still fit in this many complete quartets. */
    unsigned char output[BASE64_BUFFER_SIZE / 4U * 3U];
    PlatformBase64DecodeTable table;
    unsigned int count = 0U, pads = 0U, bits = 0U;
    int finished = 0;
    long bytes;

    platform_base64_init_decode_table(&table);
    while ((bytes = platform_read(fd, input, sizeof(input))) > 0) {
        size_t n = (size_t)bytes;
        size_t i = 0U;
        size_t used = 0U;
        while (i < n) {
            unsigned char ch;
            if (!count && !finished) {
                /* Do not speculatively decode a vector across a line break
                   at the default wrap width. All quartets are still checked. */
                size_t limit = (n - i) / 4U;
                if (!strict && n - i > BASE64_DEFAULT_WRAP && input[i + BASE64_DEFAULT_WRAP] == '\n')
                    limit = BASE64_DEFAULT_WRAP / 4U;
                size_t groups = platform_base64_decode_quartets(input + i, output + used, limit,
                                                                &table, n > BASE64_SMALL_INPUT);
                i += groups * 4U;
                used += groups * 3U;
                if (i == n) break;
            }
            ch = input[i++];
            if (!strict && rt_is_space((char)ch)) continue;
            if (finished) return -1;
            bits <<= 6U;
            if (ch == '=') {
                if (count < 2U) return -1;
                ++pads;
            } else {
                if (pads || table.map[ch] == 255U) return -1;
                bits |= table.map[ch];
            }
            if (++count == 4U) {
                if (strict && ((pads == 2U && (bits & 0xffffU)) || (pads == 1U && (bits & 0xffU)))) return -1;
                output[used++] = (unsigned char)(bits >> 16U);
                if (pads < 2U) output[used++] = (unsigned char)(bits >> 8U);
                if (!pads) output[used++] = (unsigned char)bits;
                finished = pads != 0U;
                count = bits = 0U;
            }
        }
        if (rt_write_all(1, output, used) != 0) return -1;
    }
    return bytes < 0 || count ? -1 : 0;
}

int main(int argc, char **argv) {
    int argi = 1;
    const char *path = "-";
    int fd;
    int should_close;
    int decode_mode = 0;
    int strict = 0;
    int wrap_given = 0;
    unsigned int wrap = BASE64_DEFAULT_WRAP;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        if (rt_strcmp(argv[argi], "-d") == 0 || rt_strcmp(argv[argi], "--decode") == 0) {
            decode_mode = 1;
        } else if (rt_strcmp(argv[argi], "--strict") == 0) {
            strict = 1;
        } else if (rt_strncmp(argv[argi], "-w", 2U) == 0) {
            unsigned long long value;
            const char *text = argv[argi] + 2;
            if (*text == '\0' && argi + 1 < argc) text = argv[++argi];
            if (rt_parse_uint(text, &value) != 0 || value > 4096ULL) {
                tool_write_error("base64", "invalid wrap", 0);
                return 1;
            }
            wrap = (unsigned int)value;
            wrap_given = 1;
        } else if (rt_strcmp(argv[argi], "-h") == 0 || rt_strcmp(argv[argi], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            tool_write_error("base64", "unknown option: ", argv[argi]);
            return 1;
        }
        argi += 1;
    }
    if (strict && wrap_given && wrap) {
        tool_write_error("base64", "--strict conflicts with nonzero wrap", 0);
        return 1;
    }
    if (strict) wrap = 0U;
    if (argi < argc) path = argv[argi++];
    if (argi != argc) {
        print_usage();
        return 1;
    }
    if (tool_open_input(path, &fd, &should_close) != 0) {
        tool_write_error("base64", "cannot open ", path);
        return 1;
    }
    if ((decode_mode ? decode_fd(fd, strict) : encode_fd(fd, wrap)) != 0) {
        tool_close_input(fd, should_close);
        tool_write_error("base64", decode_mode ? "decode failed" : "encode failed", 0);
        return 1;
    }
    tool_close_input(fd, should_close);
    return 0;
}
