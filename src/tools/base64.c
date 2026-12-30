#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define BASE64_BUFFER_SIZE 16384U

static const char BASE64_ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void print_usage(void) {
    tool_write_usage("base64", "[-d] [--strict] [-w COLS] [FILE]");
}

static void encode_triplets(const unsigned char *input, unsigned char *out, size_t groups) {
    while (groups != 0U) {
        unsigned int bits = ((unsigned int)input[0] << 16U) | ((unsigned int)input[1] << 8U) | input[2];
        out[0] = BASE64_ALPHABET[bits >> 18U];
        out[1] = BASE64_ALPHABET[(bits >> 12U) & 63U];
        out[2] = BASE64_ALPHABET[(bits >> 6U) & 63U];
        out[3] = BASE64_ALPHABET[bits & 63U];
        input += 3U;
        out += 4U;
        --groups;
    }
}

static int encode_fd(int fd, unsigned int wrap) {
    unsigned char input[BASE64_BUFFER_SIZE + 2U];
    unsigned char output[BASE64_BUFFER_SIZE];
    size_t carry = 0U, used = 0U;
    unsigned int column = 0U;

    for (;;) {
        long bytes = platform_read(fd, input + carry, BASE64_BUFFER_SIZE);
        size_t n, i = 0U;
        if (bytes < 0) return -1;
        n = carry + (size_t)bytes;
        while (i + 3U <= n || (bytes == 0 && i < n)) {
            size_t groups = (n - i) / 3U;
            size_t space;

            /* Reserve room for a split quartet (width one) and the final LF. */
            if (used + 9U > sizeof(output) && tool_output_flush_buffer(1, output, &used) != 0) return -1;
            space = (sizeof(output) - used - 1U) / 4U;
            if (groups > space) groups = space;
            if (wrap && groups > (wrap - column) / 4U) groups = (wrap - column) / 4U;
            if (groups) {
                encode_triplets(input + i, output + used, groups);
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
                encode_triplets(input + i, quad, 1U);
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
    unsigned char map[256];
    unsigned int count = 0U, pads = 0U, bits = 0U, k;
    int finished = 0;
    long bytes;

    for (k = 0; k < 256U; ++k) map[k] = 255U;
    for (k = 0; k < 64U; ++k) map[(unsigned char)BASE64_ALPHABET[k]] = (unsigned char)k;
    while ((bytes = platform_read(fd, input, sizeof(input))) > 0) {
        long i = 0;
        size_t used = 0U;
        while (i < bytes) {
            unsigned char ch;
            if (!count && !finished) {
                while (i + 4 <= bytes) {
                    unsigned int a = map[input[i]], b = map[input[i + 1]];
                    unsigned int c = map[input[i + 2]], d = map[input[i + 3]];
                    if ((a | b | c | d) >= 64U) break;
                    output[used++] = (unsigned char)((a << 2U) | (b >> 4U));
                    output[used++] = (unsigned char)((b << 4U) | (c >> 2U));
                    output[used++] = (unsigned char)((c << 6U) | d);
                    i += 4;
                }
                if (i == bytes) break;
            }
            ch = input[i++];
            if (!strict && rt_is_space((char)ch)) continue;
            if (finished) return -1;
            bits <<= 6U;
            if (ch == '=') {
                if (count < 2U) return -1;
                ++pads;
            } else {
                if (pads || map[ch] == 255U) return -1;
                bits |= map[ch];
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
    unsigned int wrap = 76U;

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
