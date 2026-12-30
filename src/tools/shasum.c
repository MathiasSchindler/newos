#include "hash_util.h"
#include "runtime.h"
#include "tool_util.h"

#define SHASUM_USAGE "[-a 1|256|512] [-bt] [--tag] [-c [-qsw] [--strict]] [-z] [FILE ...]"

typedef struct {
    int check, quiet, status, strict, warn, zero;
} CheckOptions;

static HashStreamFunction stream_for(size_t size) {
    if (size == HASH_SHA1_SIZE) return hash_sha1_stream;
    if (size == HASH_SHA256_SIZE) return hash_sha256_stream;
    if (size == HASH_SHA512_SIZE) return hash_sha512_stream;
    return 0;
}

static const char *tag_for(size_t size) {
    return size == HASH_SHA1_SIZE ? "SHA1" : size == HASH_SHA256_SIZE ? "SHA256" : "SHA512";
}

static int parse_line(char *line, size_t length, int zero, unsigned char *digest,
                      size_t *size, char **path) {
    int escaped = !zero && *line == '\\';
    if (escaped) {
        ++line;
        --length;
    }
    const char *hex = line;
    if (tool_starts_with(line, "SHA")) {
        if (tool_starts_with(line, "SHA1 (")) *size = HASH_SHA1_SIZE;
        else if (tool_starts_with(line, "SHA256 (")) *size = HASH_SHA256_SIZE;
        else if (tool_starts_with(line, "SHA512 (")) *size = HASH_SHA512_SIZE;
        else return -1;
        size_t prefix = rt_strlen(tag_for(*size)) + 2U;
        if (length <= prefix + 4U + *size * 2U) return -1;
        char *end = line + length - *size * 2U - 4U;
        if (rt_strncmp(end, ") = ", 4U)) return -1;
        *end = '\0';
        *path = line + prefix;
        hex = end + 4;
    } else {
        size_t digits = 0;
        while (digits < length && line[digits] != ' ') ++digits;
        if (digits % 2U || !stream_for(digits / 2U) || length <= digits + 2U ||
            (line[digits + 1U] != ' ' && line[digits + 1U] != '*')) return -1;
        *size = digits / 2U;
        *path = line + digits + 2U;
    }
    if (hash_parse_hex_digest(hex, *size, digest)) return -1;
    if (escaped) {
        char *dest = *path;
        for (char *p = *path; *p; ++p) {
            if (*p == '\\') {
                ++p;
                if (*p != '\\' && *p != 'n') return -1;
                *dest++ = *p == 'n' ? '\n' : '\\';
            } else *dest++ = *p;
        }
        *dest = '\0';
    }
    return 0;
}

static int check_manifest(int fd, const char *name, const CheckOptions *options) {
    ToolRecordReader reader;
    ToolByteBuffer record;
    int failed = 0, checked = 0, malformed = 0;
    tool_record_reader_init(&reader, fd, options->zero ? '\0' : '\n');
    tool_byte_buffer_init(&record);
    for (;;) {
        int more;
        if (tool_record_reader_next_buffer(&reader, &record, &more)) {
            tool_write_error("shasum", "cannot read checksum list: ", name);
            failed = 1;
            break;
        }
        if (!more) break;
        char *line = (char *)record.data;
        size_t length = record.size;
        if (!options->zero && length && line[length - 1U] == '\r') line[--length] = '\0';
        if (!length || *line == '#') continue;
        unsigned char expected[HASH_SHA512_SIZE], actual[HASH_SHA512_SIZE];
        char *path;
        size_t size;
        if (rt_strlen(line) != length || parse_line(line, length, options->zero, expected, &size, &path)) {
            malformed = 1;
            if (options->warn && !options->status) tool_write_error("shasum", "invalid checksum line in ", name);
            continue;
        }
        checked = 1;
        int input, close_input;
        int error = tool_open_input(path, &input, &close_input);
        if (!error) {
            error = stream_for(size)(input, actual);
            tool_close_input(input, close_input);
        }
        int ok = !error && hash_compare_digest(expected, actual, size);
        if (!ok) failed = 1;
        if (!options->status && (!ok || !options->quiet)) {
            const char *message = error ? ": FAILED open or read" : ok ? ": OK" : ": FAILED";
            if (rt_write_cstr(1, path) || rt_write_line(1, message)) {
                tool_write_error("shasum", "write error", 0);
                failed = 1;
                break;
            }
        }
    }
    tool_byte_buffer_free(&record);
    if (!options->status) {
        if (!checked && !failed) tool_write_error("shasum", "no properly formatted SHA checksum lines in ", name);
        else if (malformed && !options->warn) tool_write_error("shasum", "WARNING: malformed checksum lines in ", name);
    }
    return failed || !checked || (options->strict && malformed);
}

int main(int argc, char **argv) {
    CheckOptions options = {0};
    size_t size = HASH_SHA1_SIZE;
    int binary = 0, text = 0, tag = 0, i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--help") || !rt_strcmp(arg, "-h")) {
            tool_write_usage("shasum", SHASUM_USAGE);
            return 0;
        }
        if (!rt_strcmp(arg, "--tag")) tag = 1;
        else if (!rt_strcmp(arg, "--strict")) options.strict = 1;
        else {
            const char *flags = arg + 1;
            if (!rt_strcmp(arg, "--binary")) flags = "b";
            else if (!rt_strcmp(arg, "--text")) flags = "t";
            else if (!rt_strcmp(arg, "--check")) flags = "c";
            else if (!rt_strcmp(arg, "--quiet")) flags = "q";
            else if (!rt_strcmp(arg, "--status")) flags = "s";
            else if (!rt_strcmp(arg, "--warn")) flags = "w";
            else if (!rt_strcmp(arg, "--zero")) flags = "z";
            else if (!rt_strcmp(arg, "--algorithm") || tool_starts_with(arg, "--algorithm=")) flags = "a";
            while (*flags) {
                switch (*flags++) {
                    case 'b': binary = 1; break;
                    case 't': text = 1; break;
                    case 'c': options.check = 1; break;
                    case 'q': options.quiet = 1; break;
                    case 's': options.status = 1; break;
                    case 'w': options.warn = 1; break;
                    case 'z': options.zero = 1; break;
                    case 'a': {
                        const char *value = flags;
                        if (tool_starts_with(arg, "--algorithm=")) value = arg + 12;
                        else if (!*value && i < argc) value = argv[i++];
                        if (!rt_strcmp(value, "1")) size = HASH_SHA1_SIZE;
                        else if (!rt_strcmp(value, "256")) size = HASH_SHA256_SIZE;
                        else if (!rt_strcmp(value, "512")) size = HASH_SHA512_SIZE;
                        else goto usage;
                        flags = "";
                        break;
                    }
                    default: goto usage;
                }
            }
        }
    }
    if ((binary && text) || (tag && options.check)) goto usage;
    if (!options.check) {
        if (options.quiet || options.status || options.warn || options.strict) goto usage;
        HashSumFormat format = {binary, options.zero, 1, tag ? tag_for(size) : 0};
        return hash_sum_files("shasum", size, stream_for(size), &format, argc - i, argv + i);
    }
    int failed = 0;
    do {
        const char *name = i < argc ? argv[i++] : "-";
        int fd, close_input;
        if (tool_open_input(name, &fd, &close_input)) {
            tool_write_error("shasum", "cannot open ", name);
            failed = 1;
            continue;
        }
        if (check_manifest(fd, name, &options)) failed = 1;
        tool_close_input(fd, close_input);
    } while (i < argc);
    return failed;
usage:
    tool_write_usage("shasum", SHASUM_USAGE);
    return 1;
}
