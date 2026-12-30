#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/wc.h"

enum {
    WC_LINES = 1U,
    WC_WORDS = 2U,
    WC_CHARS = 4U,
    WC_BYTES = 8U,
    WC_WIDTH = 16U,
    WC_DEFAULT = WC_LINES | WC_WORDS | WC_BYTES,
    WC_ALL = WC_DEFAULT | WC_CHARS | WC_WIDTH
};

typedef struct {
    WcTextCounts text;
    unsigned long long chars;
    unsigned long long bytes;
    unsigned long long max_width;
} WcStats;

typedef struct {
    unsigned long long column;
    RtGraphemeState cluster;
    RtAnsiState ansi;
    unsigned int ambiguous_width;
} WcDisplay;

static int print_counts(unsigned int flags, const WcStats *stats, const char *name) {
    if (tool_json_is_enabled()) {
        if (tool_json_begin_event(1, "wc", "stdout", "wc_result") != 0 ||
            rt_write_cstr(1, ",\"data\":{\"file\":") != 0 ||
            (name && rt_strcmp(name, "-") != 0 ? tool_json_write_string(1, name) : rt_write_cstr(1, "null")) != 0 ||
            tool_json_field_uint(1, "lines", stats->text.lines) != 0 ||
            tool_json_field_uint(1, "words", stats->text.words) != 0 ||
            tool_json_field_uint(1, "chars", stats->chars) != 0 ||
            tool_json_field_uint(1, "bytes", stats->bytes) != 0 ||
            tool_json_field_uint(1, "max_line_length", stats->max_width) != 0 ||
            rt_write_char(1, '}') != 0) return -1;
        return tool_json_end_event(1);
    }

    const unsigned long long values[] = {
        stats->text.lines, stats->text.words, stats->chars, stats->bytes, stats->max_width
    };
    char row[5 * 21 + 1];
    size_t used = 0U;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        if (!(flags & (1U << i))) continue;
        if (used) row[used++] = ' ';
        if (name) {
            for (size_t n = tool_count_decimal_digits(values[i]); n < 7U; ++n) row[used++] = ' ';
        }
        rt_unsigned_to_string(values[i], row + used, sizeof(row) - used);
        used += rt_strlen(row + used);
    }
    row[used++] = name ? ' ' : '\n';
    if (rt_write_all(1, row, used) != 0) return -1;
    return name ? rt_write_line(1, name) : 0;
}

static void finish_width(WcDisplay *display, WcStats *stats) {
    display->column += rt_grapheme_state_finish(&display->cluster);
    if (display->column > stats->max_width) stats->max_width = display->column;
}

static void account_width(WcDisplay *display, WcStats *stats, unsigned int cp) {
    int hidden = (display->ansi != RT_ANSI_TEXT || cp == '\033') && rt_ansi_consume(&display->ansi, cp);
    if (cp == '\n') {
        finish_width(display, stats);
        display->column = 0ULL;
    } else if (!hidden) {
        if (cp < 0x20U || (cp >= 0x7fU && cp < 0xa0U)) {
            finish_width(display, stats);
            if (cp == '\r') display->column = 0ULL;
            else if (cp == '\b' && display->column) --display->column;
            else if (cp == '\t') display->column += 8U - display->column % 8U;
        } else {
            unsigned int completed;
            rt_grapheme_state_push(&display->cluster, cp, display->ambiguous_width, &completed);
            display->column += completed;
        }
    }
}

static void count_word(WcTextCounts *counts, int space) {
    counts->words += !space && !counts->in_word;
    counts->in_word = !space;
}

static size_t scan_text(const char *buffer, size_t length, int eof, unsigned int flags,
                        WcStats *stats, WcDisplay *display) {
    size_t i = 0U;
    while (i < length) {
        unsigned int cp = (unsigned char)buffer[i];
        if (cp < 0x80U) {
            if (!(flags & WC_WIDTH) || (display->ansi == RT_ANSI_TEXT && cp >= ' ' && cp < 0x7fU)) {
                size_t run = platform_wc_ascii((const unsigned char *)buffer + i, length - i,
                                               flags & WC_WORDS, flags & WC_WIDTH, &stats->text);
                if (flags & WC_WIDTH) {
                    display->column += rt_grapheme_state_push_ascii(&display->cluster, buffer + i, run);
                }
                stats->chars += run;
                i += run;
                continue;
            }
            ++i;
        } else {
            if (!eof && length - i < 4U && rt_utf8_sequence_length((unsigned char)cp) > length - i) break;
            /* Invalid input consumes one byte and produces one replacement character. */
            (void)rt_utf8_decode(buffer, length, &i, &cp);
        }
        ++stats->chars;
        stats->text.lines += cp == '\n';
        if (flags & WC_WORDS) count_word(&stats->text, rt_unicode_is_space(cp));
        if (flags & WC_WIDTH) account_width(display, stats, cp);
    }
    return i;
}

static int count_stream(int fd, unsigned int flags, unsigned int ambiguous_width, WcStats *stats) {
    char buffer[PLATFORM_WC_BLOCK_SIZE];
    WcDisplay display = {0};
    size_t carry = 0U;
    display.ambiguous_width = ambiguous_width;

    for (;;) {
        long bytes = platform_read(fd, buffer + carry, sizeof(buffer) - carry);
        if (bytes < 0) return -1;
        size_t length = carry + (size_t)bytes;
        stats->bytes += (unsigned long long)bytes;
        if (flags & (WC_WORDS | WC_CHARS | WC_WIDTH)) {
            size_t done = scan_text(buffer, length, !bytes, flags, stats, &display);
            carry = length - done;
            if (carry) memmove(buffer, buffer + done, carry);
        } else if (flags & WC_LINES) {
            stats->text.lines += platform_wc_newlines((const unsigned char *)buffer, length);
        } else if (bytes > 0 && stats->bytes == sizeof(buffer)) {
            /* Read first so directories and virtual files are not mistaken for
               empty files. Pipes and other nonseekable streams keep scanning. */
            long long current = platform_seek(fd, 0, PLATFORM_SEEK_CUR);
            if (current > 0) {
                long long end = platform_seek(fd, 0, PLATFORM_SEEK_END);
                if (end >= current) {
                    stats->bytes += (unsigned long long)(end - current);
                    return 0;
                }
                if (end >= 0 && platform_seek(fd, current, PLATFORM_SEEK_SET) != current) return -1;
            }
        }
        if (!bytes) break;
    }
    if (flags & WC_WIDTH) finish_width(&display, stats);
    return 0;
}

static unsigned int parse_selection(const char *flag) {
    static const char letters[] = "lwmcL";
    static const char names[][16] = {"lines", "words", "chars", "bytes", "max-line-length"};
    unsigned int selection = 0U;
    if (flag[1] == '-') {
        for (size_t i = 0; letters[i]; ++i) {
            if (rt_strcmp(flag + 2, names[i]) == 0) return 1U << i;
        }
        return 0U;
    }
    for (const char *p = flag + 1; *p; ++p) {
        size_t i = 0U;
        while (letters[i] && letters[i] != *p) ++i;
        if (!letters[i]) return 0U;
        selection |= 1U << i;
    }
    return selection;
}

int main(int argc, char **argv) {
    ToolOptState opt;
    unsigned int flags = 0U;
    WcStats total = {0};
    int result, status = 0;

    tool_opt_init(&opt, argc, argv, "wc", "[-lwcmL] [--json] [file ...]");
    while ((result = tool_opt_next(&opt)) == TOOL_OPT_FLAG) {
        unsigned int selection = parse_selection(opt.flag);
        if (!selection) {
            tool_write_usage(opt.prog, opt.usage_suffix);
            return 1;
        }
        flags |= selection;
    }
    if (result == TOOL_OPT_HELP) {
        tool_write_usage(opt.prog, opt.usage_suffix);
        return 0;
    }
    if (result == TOOL_OPT_ERROR) return 1;
    if (!flags) flags = WC_DEFAULT;
    if (tool_json_is_enabled()) flags = WC_ALL;
    unsigned int ambiguous_width = flags & WC_WIDTH ? tool_unicode_ambiguous_width() : 1U;
    int files = argc - opt.argi;
    for (int i = 0; i < (files ? files : 1); ++i) {
        const char *name = files ? argv[opt.argi + i] : 0;
        int fd, should_close;
        WcStats stats = {0};
        if (tool_open_input(name, &fd, &should_close) != 0) {
            tool_write_error("wc", "cannot open ", name);
            status = 1;
            continue;
        }
        result = count_stream(fd, flags, ambiguous_width, &stats);
        tool_close_input(fd, should_close);
        if (result != 0) {
            tool_write_error("wc", "read error on ", name ? name : "stdin");
            status = 1;
            continue;
        }
        if (print_counts(flags, &stats, name) != 0) goto write_error;
        if (stats.bytes > ~0ULL - total.bytes) {
            tool_write_error("wc", "byte total overflow", 0);
            return 1;
        }
        total.text.lines += stats.text.lines;
        total.text.words += stats.text.words;
        total.chars += stats.chars;
        total.bytes += stats.bytes;
        if (stats.max_width > total.max_width) total.max_width = stats.max_width;
    }
    if (files > 1 && print_counts(flags, &total, "total") != 0) goto write_error;
    return status;

write_error:
    tool_write_error("wc", "write error", 0);
    return 1;
}
