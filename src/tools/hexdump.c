#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define HEXDUMP_IO_BUFFER_SIZE 65536U

typedef enum {
    HEXDUMP_FORMAT_CANONICAL,
    HEXDUMP_FORMAT_HEX16,
    HEXDUMP_FORMAT_DEC16,
    HEXDUMP_FORMAT_OCT16
} HexdumpFormat;

typedef enum {
    HEXDUMP_ADDRESS_HEX,
    HEXDUMP_ADDRESS_DECIMAL,
    HEXDUMP_ADDRESS_OCTAL,
    HEXDUMP_ADDRESS_NONE
} HexdumpAddressBase;

static const char hex[] = "0123456789abcdef";

static char *address(char *out, unsigned long long offset, HexdumpAddressBase base) {
    if (base == HEXDUMP_ADDRESS_NONE) return out;
    if (base == HEXDUMP_ADDRESS_HEX && offset <= 0xffffffffULL) {
        for (unsigned int i = 8; i; --i) {
            out[i - 1] = hex[offset & 15U];
            offset >>= 4;
        }
        return out + 8;
    }
    unsigned int radix = base == HEXDUMP_ADDRESS_DECIMAL ? 10U : base == HEXDUMP_ADDRESS_OCTAL ? 8U : 16U;
    return out + tool_buffer_append_padded_base(out, 24, 0, offset, radix, 8);
}

typedef struct {
    unsigned long long skip;
    unsigned long long limit;
    int has_limit;
    HexdumpFormat format;
    HexdumpAddressBase address_base;
} HexdumpOptions;

static char *canonical(char *out, const unsigned char *data, size_t length) {
    *out++ = ' ';
    *out++ = ' ';
    char *ascii = out + 16 * 3 + 2;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = data[i];
        *out++ = hex[c >> 4];
        *out++ = hex[c & 15];
        *out++ = ' ';
        ascii[i] = c >= 32 && c <= 126 ? (char)c : '.';
    }
    if (length < 16) memset(out, ' ', (16 - length) * 3);
    ascii[-2] = ' ';
    ascii[-1] = '|';
    ascii[length] = '|';
    return ascii + length + 1;
}

static char *words(char *out, const unsigned char *data, size_t length, const HexdumpOptions *options) {
    HexdumpFormat format = options->format;
    unsigned int width = format == HEXDUMP_FORMAT_HEX16 ? 4U : format == HEXDUMP_FORMAT_DEC16 ? 5U : 6U;
    for (size_t i = 0; i < length; i += 2) {
        unsigned int value = data[i];
        if (i + 1 < length) value |= (unsigned int)data[i + 1] << 8;
        if (i || options->address_base != HEXDUMP_ADDRESS_NONE) *out++ = ' ';
        if (format == HEXDUMP_FORMAT_HEX16) {
            out[0] = hex[value >> 12];
            out[1] = hex[(value >> 8) & 15U];
            out[2] = hex[(value >> 4) & 15U];
            out[3] = hex[value & 15U];
        } else if (format == HEXDUMP_FORMAT_DEC16) {
            for (unsigned int j = 5; j; --j) {
                out[j - 1] = (char)('0' + value % 10U);
                value /= 10U;
            }
        } else {
            for (unsigned int j = 6; j; --j) {
                out[j - 1] = (char)('0' + (value & 7U));
                value >>= 3;
            }
        }
        out += width;
    }
    return out;
}

static int dump_stream(int fd, const HexdumpOptions *options) {
    unsigned char buffer[HEXDUMP_IO_BUFFER_SIZE];
    ToolOutputBuffer output;
    unsigned long long offset = options->skip;
    unsigned long long remaining = options->limit;
    size_t carry = 0;
    tool_output_buffer_init(&output, 1);
    if (tool_discard_input_bytes(fd, options->skip)) return -1;
    for (;;) {
        size_t want = sizeof(buffer) - carry;
        if (options->has_limit && remaining < want) want = (size_t)remaining;
        long got = want ? platform_read(fd, buffer + carry, want) : 0;
        if (got < 0) return -1;
        if (options->has_limit) remaining -= (size_t)got;
        size_t length = carry + (size_t)got;
        int last = !got || (options->has_limit && !remaining);
        size_t pos = 0;
        while (length - pos >= 16 || (last && pos < length)) {
            size_t n = length - pos < 16 ? length - pos : 16;
            /* At most 22 octal offset digits and 70 canonical columns. */
            if (sizeof(output.buffer) - output.length < 92 && tool_output_buffer_flush(&output)) return -1;
            char *out = address(output.buffer + output.length, offset, options->address_base);
            if (options->format == HEXDUMP_FORMAT_CANONICAL) out = canonical(out, buffer + pos, n);
            else out = words(out, buffer + pos, n, options);
            *out++ = '\n';
            output.length = (size_t)(out - output.buffer);
            offset += n;
            pos += n;
        }
        if (last) break;
        carry = length - pos;
        if (carry) memmove(buffer, buffer + pos, carry);
    }
    if (options->address_base != HEXDUMP_ADDRESS_NONE) {
        char row[24];
        char *end = address(row, offset, options->address_base);
        *end++ = '\n';
        if (tool_output_buffer_write(&output, row, (size_t)(end - row))) return -1;
    }
    return tool_output_buffer_flush(&output);
}

static int parse_options(int argc, char **argv, HexdumpOptions *options, int *first_file) {
    int i = 1;

    options->skip = 0ULL;
    options->limit = 0ULL;
    options->has_limit = 0;
    options->format = HEXDUMP_FORMAT_CANONICAL;
    options->address_base = HEXDUMP_ADDRESS_HEX;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        const char *arg = argv[i];
        const char *value = 0;

        if (rt_strcmp(arg, "--") == 0) {
            i += 1;
            break;
        }
        if (rt_strcmp(arg, "-C") == 0 || rt_strcmp(arg, "-v") == 0) {
            if (rt_strcmp(arg, "-C") == 0) {
                options->format = HEXDUMP_FORMAT_CANONICAL;
            }
            i += 1;
            continue;
        }
        if (rt_strcmp(arg, "-x") == 0 || rt_strcmp(arg, "-d") == 0 || rt_strcmp(arg, "-o") == 0) {
            if (rt_strcmp(arg, "-x") == 0) {
                options->format = HEXDUMP_FORMAT_HEX16;
            } else if (rt_strcmp(arg, "-d") == 0) {
                options->format = HEXDUMP_FORMAT_DEC16;
            } else {
                options->format = HEXDUMP_FORMAT_OCT16;
            }
            i += 1;
            continue;
        }
        if (rt_strcmp(arg, "-n") == 0 || rt_strcmp(arg, "-s") == 0 || rt_strcmp(arg, "-A") == 0) {
            if (i + 1 >= argc) {
                return -1;
            }
            value = argv[++i];
        } else if (arg[1] == 'n' || arg[1] == 's' || arg[1] == 'A') {
            value = arg + 2;
        } else {
            break;
        }

        if (arg[1] == 'n') {
            if (rt_parse_uint(value, &options->limit) != 0) {
                return -1;
            }
            options->has_limit = 1;
        } else if (arg[1] == 's') {
            if (rt_parse_uint(value, &options->skip) != 0) {
                return -1;
            }
        } else if (arg[1] == 'A') {
            if (rt_strcmp(value, "x") == 0) {
                options->address_base = HEXDUMP_ADDRESS_HEX;
            } else if (rt_strcmp(value, "d") == 0) {
                options->address_base = HEXDUMP_ADDRESS_DECIMAL;
            } else if (rt_strcmp(value, "o") == 0) {
                options->address_base = HEXDUMP_ADDRESS_OCTAL;
            } else if (rt_strcmp(value, "n") == 0) {
                options->address_base = HEXDUMP_ADDRESS_NONE;
            } else {
                return -1;
            }
        }
        i += 1;
    }

    *first_file = i;
    return 0;
}

int main(int argc, char **argv) {
    HexdumpOptions options;
    int first_file;
    int exit_code = 0;
    int i;

    if (parse_options(argc, argv, &options, &first_file) != 0) {
        rt_write_line(2, "Usage: hexdump [-C|-x|-d|-o] [-A BASE] [-v] [-s OFFSET] [-n LENGTH] [file ...]");
        return 1;
    }

    if (first_file == argc) {
        return dump_stream(0, &options) == 0 ? 0 : 1;
    }

    for (i = first_file; i < argc; ++i) {
        int fd;
        int should_close;

        if (tool_open_input(argv[i], &fd, &should_close) != 0) {
            rt_write_cstr(2, "hexdump: cannot open ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
            continue;
        }

        if (dump_stream(fd, &options) != 0) {
            rt_write_cstr(2, "hexdump: read error on ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
        }

        tool_close_input(fd, should_close);
    }

    return exit_code;
}
