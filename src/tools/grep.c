#include "platform.h"
#include "concurrency.h"
#include "runtime.h"
#include "tool_util.h"
#include "../platform/common/grep.h"

#define GREP_DEFAULT_MAX_WORKERS 4U
#define GREP_USAGE "[-EinvrcqloFw] [-A NUM] [-B NUM] [-C NUM] [--color[=WHEN]] [-e PATTERN]... [PATTERN] [file ...]"

typedef struct {
    ToolByteBuffer text;
    ToolByteBuffer normalized;
    ToolRegexPattern search;
} GrepPattern;

typedef struct {
    unsigned int child, sibling, fail, length;
    unsigned char byte;
} LiteralNode;

typedef struct {
    LiteralNode *nodes;
    unsigned int root[256];
    size_t longest;
    unsigned int starts;
    unsigned char first, second;
    unsigned char initial[32];
    unsigned char skip[256];
} LiteralSearch;

typedef struct {
    ToolArray patterns;
    LiteralSearch literals;
    int anchored_start, anchored_end;
    int show_line_no;
    int ignore_case;
    int invert_match;
    int recursive;
    int count_only;
    int quiet;
    int list_files;
    int fixed_strings;
    int extended_regex;
    int only_matching;
    int whole_word;
    unsigned long long before_context;
    unsigned long long after_context;
    int color;
} GrepOptions;

typedef struct {
    ToolOutputBuffer buffer;
    int printed_group;
} GrepOutput;

typedef struct {
    const GrepOptions *options;
    GrepOutput *output;
    const char *label;
    int show_label;
    unsigned long long line_no;
    unsigned long long count;
    unsigned long long after;
    unsigned long long last_printed;
    ToolArray before;
    size_t first;
    size_t pending;
} GrepStream;

typedef struct {
    size_t start;
    size_t end;
} GrepMatch;

enum {
    GREP_STOP = 1,
    GREP_SERIAL = 3,
    GREP_WRITE = -1,
    GREP_READ = -2,
    GREP_OPEN = -3,
    GREP_MEMORY = -4,
    GREP_LIMIT = -5,
    GREP_BINARY = -6
};

static void report_error(int error, const char *path) {
    switch (error) {
        case GREP_WRITE: tool_write_error("grep", "write error", 0); break;
        case GREP_OPEN: tool_write_error("grep", "cannot open ", path); break;
        case GREP_READ: tool_write_error("grep", "read error on ", path); break;
        case GREP_MEMORY: tool_write_error("grep", "out of memory", 0); break;
        case GREP_LIMIT: tool_write_error("grep", "regex match limit exceeded on ", path); break;
        case GREP_BINARY: tool_write_error("grep", "NUL byte in text input: ", path); break;
    }
}

static int add_patterns(GrepOptions *options, const char *text) {
    for (;;) {
        size_t length = 0U;
        GrepPattern *pattern = tool_array_append(&options->patterns);
        while (text[length] && text[length] != '\n') ++length;
        if (length > 65536U) {
            tool_write_error("grep", "pattern exceeds 64 KiB", 0);
            return -1;
        }
        if (!pattern || tool_byte_buffer_append_text(&pattern->text, text, length) != 0) {
            report_error(GREP_MEMORY, 0);
            return -1;
        }
        if (!text[length]) return 0;
        text += length + 1U;
    }
}

static unsigned int transition(const LiteralSearch *search, unsigned int state, unsigned char ch) {
    if (!state) return search->root[ch];
    unsigned int i = search->nodes[state].child;
    while (i && search->nodes[i].byte != ch) i = search->nodes[i].sibling;
    return i;
}

/* Aho-Corasick with a dense root and sparse edges below it. Only the
   longest suffix at a given end position can win leftmost-longest. */
static int prepare_literals(GrepOptions *options) {
    LiteralSearch *search = &options->literals;
    const GrepPattern *patterns = (const GrepPattern *)options->patterns.data;
    size_t capacity = 1;
    if (options->ignore_case || options->whole_word) return 0;
    for (size_t i = 0; i < options->patterns.count; ++i) {
        const ToolRegexPattern *p = &patterns[i].search;
        if (!p->literal || !p->length) return 0;
        if (p->length > (size_t)~0U - capacity) return -1;
        capacity += p->length;
    }
    if (options->patterns.count == 1 && patterns->search.length <= 255) {
        const ToolRegexPattern *p = &patterns->search;
        size_t n = p->length;
        search->longest = n;
        search->first = (unsigned char)p->pattern[0];
        rt_memset(search->skip, (int)n, sizeof(search->skip));
        for (size_t i = 0; i + 1 < n; ++i)
            search->skip[(unsigned char)p->pattern[i]] = (unsigned char)(n - 1 - i);
        return 0;
    }
    LiteralNode *nodes = search->nodes = rt_malloc_array(capacity, sizeof(*nodes));
    if (!nodes) return -1;
    nodes[0] = (LiteralNode){0};
    unsigned int count = 1;
    for (size_t i = 0; i < options->patterns.count; ++i) {
        const ToolRegexPattern *p = &patterns[i].search;
        unsigned int state = 0;
        for (size_t j = 0; j < p->length; ++j) {
            unsigned char c = (unsigned char)p->pattern[j];
            unsigned int next = transition(search, state, c);
            if (!next) {
                next = count++;
                nodes[next] = (LiteralNode){.byte = c, .sibling = nodes[state].child};
                nodes[state].child = next;
                if (!state) {
                    search->root[c] = next;
                    search->initial[c >> 3] |= (unsigned char)(1U << (c & 7U));
                    if (!search->starts) search->first = c;
                    search->second = c;
                    ++search->starts;
                }
            }
            state = next;
        }
        nodes[state].length = (unsigned int)p->length;
        if (p->length > search->longest) search->longest = p->length;
    }
    unsigned int *queue = rt_malloc_array(count, sizeof(*queue));
    if (!queue) return -1;
    size_t end = 0;
    for (unsigned int i = nodes[0].child; i; i = nodes[i].sibling) queue[end++] = i;
    for (size_t at = 0; at < end; ++at) {
        unsigned int parent = queue[at];
        for (unsigned int i = nodes[parent].child; i; i = nodes[i].sibling) {
            unsigned int f = nodes[parent].fail, next;
            while (!(next = transition(search, f, nodes[i].byte)) && f) f = nodes[f].fail;
            nodes[i].fail = next;
            if (nodes[next].length > nodes[i].length) nodes[i].length = nodes[next].length;
            queue[end++] = i;
        }
    }
    rt_free(queue);
    /* Block scans must also stop at a binary-data diagnostic. */
    search->initial[0] |= 1U;
    return 0;
}

static int prepare_patterns(GrepOptions *options) {
    for (size_t i = 0; i < options->patterns.count; ++i) {
        GrepPattern *pattern = tool_array_get(&options->patterns, i);
        const char *text = (const char *)pattern->text.data;
        if (options->fixed_strings) {
            if (tool_regex_prepare_literal(&pattern->search, text, pattern->text.size, options->ignore_case)) {
                tool_write_error("grep", "invalid literal pattern", 0);
                return -1;
            }
        } else if (tool_regex_prepare_ex(&pattern->search, text, options->ignore_case,
                                         options->extended_regex, &pattern->normalized) != 0) {
            tool_write_error("grep", "invalid regular expression: ", text);
            return -1;
        }
    }
    if (options->patterns.count == 1 && !options->fixed_strings && !options->ignore_case && !options->whole_word) {
        const ToolRegexPattern *p = &((const GrepPattern *)options->patterns.data)->search;
        int start = p->length && p->pattern[0] == '^';
        int end = p->length && p->pattern[p->length - 1] == '$';
        if (start || end) {
            size_t i = (size_t)start;
            while (i < p->length - end && !tool_contains_char("\\[](){}^$.*+?|", p->pattern[i])) ++i;
            if (i == p->length - end) {
                options->anchored_start = start;
                options->anchored_end = end;
                return 0;
            }
        }
    }
    if (prepare_literals(options)) {
        report_error(GREP_MEMORY, 0);
        return -1;
    }
    return 0;
}

static size_t next_character(const char *line, size_t pos) {
    ++pos;
    while (tool_utf8_is_continuation_byte((unsigned char)line[pos])) ++pos;
    return pos;
}

static int find_next_match(const GrepOptions *options, const char *line, size_t length,
                           size_t pos, GrepMatch *match) {
    const GrepPattern *patterns = (const GrepPattern *)options->patterns.data;
    const LiteralSearch *search = &options->literals;
    int found = 0;
    if (options->anchored_start || options->anchored_end) {
        const ToolRegexPattern *p = &patterns->search;
        size_t n = p->length - options->anchored_start - options->anchored_end;
        if (n > length) return 0;
        size_t start = options->anchored_end ? length - n : 0;
        if (start < pos || (options->anchored_start && start) ||
            memcmp(line + start, p->pattern + options->anchored_start, n)) return 0;
        *match = (GrepMatch){start, start + n};
        return 1;
    }
    if (search->nodes) {
        unsigned int state = 0;
        const ToolRegexPattern *first = &patterns->search;
        int existence_only = !options->only_matching && !options->color;
        while (pos < length) {
            if (!state) {
                pos += search->starts <= 2 ?
                    platform_grep_skip(line + pos, length - pos, search->first, search->second) :
                    platform_grep_skip_set(line + pos, length - pos, search->initial);
                if (pos == length) break;
                /* A common short alternative can finish an existence check
                   without walking the trie. Keep longest-match output on it. */
                if (existence_only && first->length <= 16U && first->length <= length - pos &&
                    !memcmp(line + pos, first->pattern, first->length)) {
                    *match = (GrepMatch){pos, pos + first->length};
                    return 1;
                }
            }
            unsigned char c = (unsigned char)line[pos++];
            unsigned int next;
            while (!(next = transition(search, state, c)) && state) state = search->nodes[state].fail;
            state = next;
            size_t n = search->nodes[state].length;
            if (n && (!found || pos - n <= match->start)) {
                *match = (GrepMatch){pos - n, pos};
                if (existence_only) return 1;
                found = 1;
            }
            if (found && (!state || pos - match->start >= search->longest)) break;
        }
        return found;
    }
    if (search->longest) {
        const char *needle = patterns->search.pattern;
        size_t n = search->longest;
        if (n > length - pos) return 0;
        if (n <= 16) {
            unsigned int misses = 0;
            while (pos <= length - n) {
                size_t skipped = platform_grep_candidate(line + pos, length - n - pos + 1, needle, n);
                pos += skipped;
                if (pos > length - n) return 0;
                if (n == 1 || !memcmp(line + pos + 1, needle + 1, n - 1)) {
                    *match = (GrepMatch){pos, pos + n};
                    return 1;
                }
                ++pos;
                /* Keep the filter while it skips more than a table lookup could. */
                if (skipped >= n) misses = 0;
                if (n > 4 && ++misses == 4) break;
            }
        }
        while (pos <= length - n) {
            unsigned char last = (unsigned char)line[pos + n - 1];
            if (last == (unsigned char)needle[n - 1] && (n == 1 || !memcmp(line + pos, needle, n - 1))) {
                *match = (GrepMatch){pos, pos + n};
                return 1;
            }
            pos += search->skip[last];
        }
        return 0;
    }
    for (size_t i = 0; i < options->patterns.count; ++i) {
        size_t start, end, from = pos;
        for (;;) {
            int result = tool_regex_search_prepared(&patterns[i].search, line, from, &start, &end);
            if (result < 0) return GREP_LIMIT;
            if (!result || (found && start > match->start)) break;
            if (!options->whole_word || (rt_unicode_is_word_boundary(line, length, start) &&
                                         rt_unicode_is_word_boundary(line, length, end))) {
                if (!found || start < match->start || end > match->end) {
                    match->start = start;
                    match->end = end;
                }
                found = 1;
                if (!options->only_matching && !options->color) return 1;
                break;
            }
            if (start == length) break;
            from = next_character(line, start);
        }
    }
    return found;
}

static int print_count(ToolOutputBuffer *out, const char *label, unsigned long long count) {
    if (label && (tool_output_buffer_write_cstr(out, label) != 0 ||
                  tool_output_buffer_write_char(out, ':') != 0)) return GREP_WRITE;
    if (tool_output_buffer_write_uint(out, count) != 0) return GREP_WRITE;
    return tool_output_buffer_write_char(out, '\n');
}

static int style(GrepStream *stream, int code) {
    if (!stream->options->color) return 0;
    return tool_output_buffer_write_cstr(&stream->output->buffer, tool_style_sequence(code));
}

static int prefix(GrepStream *stream, unsigned long long number, char separator) {
    ToolOutputBuffer *out = &stream->output->buffer;
    if (stream->show_label && (style(stream, TOOL_STYLE_BOLD_MAGENTA) != 0 ||
        tool_output_buffer_write_cstr(out, stream->label) != 0 || style(stream, TOOL_STYLE_PLAIN) != 0 ||
        tool_output_buffer_write_char(out, separator) != 0)) return GREP_WRITE;
    if (stream->options->show_line_no && (style(stream, TOOL_STYLE_BOLD_GREEN) != 0 ||
        tool_output_buffer_write_uint(out, number) != 0 || style(stream, TOOL_STYLE_PLAIN) != 0 ||
        tool_output_buffer_write_char(out, separator) != 0)) return GREP_WRITE;
    return 0;
}

static int print_line(GrepStream *stream, const char *line, size_t length, unsigned long long number,
                      char separator) {
    ToolOutputBuffer *out = &stream->output->buffer;
    if (prefix(stream, number, separator) != 0) return GREP_WRITE;
    if (length < sizeof(out->buffer) - out->length) {
        if (length) memcpy(out->buffer + out->length, line, length);
        out->length += length;
        out->buffer[out->length++] = '\n';
        return 0;
    }
    if (tool_output_buffer_write(out, line, length) != 0) return GREP_WRITE;
    return tool_output_buffer_write_char(out, '\n');
}

static int print_matches(GrepStream *stream, const char *line, size_t length, GrepMatch match) {
    ToolOutputBuffer *out = &stream->output->buffer;
    const GrepOptions *options = stream->options;
    size_t rendered = 0U;

    if (!options->only_matching && prefix(stream, stream->line_no, ':') != 0) return GREP_WRITE;
    for (;;) {
        size_t next = match.end;
        if (match.end > match.start) {
            if (options->only_matching) {
                if (prefix(stream, stream->line_no, ':') != 0) return GREP_WRITE;
            } else if (tool_output_buffer_write(out, line + rendered, match.start - rendered) != 0) {
                return GREP_WRITE;
            }
            if (style(stream, TOOL_STYLE_BOLD_RED) != 0 ||
                tool_output_buffer_write(out, line + match.start, match.end - match.start) != 0 ||
                style(stream, TOOL_STYLE_PLAIN) != 0) return GREP_WRITE;
            if (options->only_matching && tool_output_buffer_write_char(out, '\n') != 0) return GREP_WRITE;
            rendered = match.end;
        } else {
            if (next == length) break;
            next = next_character(line, next);
        }
        if (next == length) break;
        int found = find_next_match(options, line, length, next, &match);
        if (found < 0) return found;
        if (!found) break;
    }
    if (options->only_matching) return 0;
    if (tool_output_buffer_write(out, line + rendered, length - rendered) != 0) return GREP_WRITE;
    return tool_output_buffer_write_char(out, '\n');
}

/* Keep only unprinted lines, and reuse their storage when the ring wraps. */
static int remember_line(GrepStream *stream, const char *line, size_t length) {
    ToolByteBuffer *slot;
    if (stream->pending < stream->options->before_context) {
        slot = stream->pending == stream->before.count ? tool_array_append(&stream->before)
                                                     : tool_array_get(&stream->before, stream->pending);
        if (!slot) return GREP_MEMORY;
        ++stream->pending;
    } else {
        slot = tool_array_get(&stream->before, stream->first);
        if (++stream->first == stream->pending) stream->first = 0U;
    }
    slot->size = 0U;
    return tool_byte_buffer_append(slot, line, length) == 0 ? 0 : GREP_MEMORY;
}

static int print_before(GrepStream *stream) {
    unsigned long long number = stream->line_no - stream->pending;
    if (stream->output->printed_group && (!stream->last_printed || number > stream->last_printed + 1ULL) &&
        tool_output_buffer_write_cstr(&stream->output->buffer, "--\n") != 0) return GREP_WRITE;
    stream->output->printed_group = 1;
    for (size_t i = 0; i < stream->pending; ++i) {
        const ToolByteBuffer *slot = tool_array_get_const(&stream->before, stream->first);
        if (print_line(stream, (const char *)slot->data, slot->size, number++, '-') != 0) return GREP_WRITE;
        if (++stream->first == stream->pending) stream->first = 0U;
    }
    stream->first = stream->pending = 0U;
    return 0;
}

static int handle_line(GrepStream *stream, const char *line, size_t length) {
    const GrepOptions *options = stream->options;
    GrepMatch match = {0};
    int found = find_next_match(options, line, length, 0U, &match);
    if (found < 0) return found;
    ++stream->line_no;
    if (found != options->invert_match) {
        ++stream->count;
        if (options->quiet) return GREP_STOP;
        if (options->list_files) {
            ToolOutputBuffer *out = &stream->output->buffer;
            if (tool_output_buffer_write_cstr(out, stream->label) != 0 ||
                tool_output_buffer_write_char(out, '\n') != 0) return GREP_WRITE;
            return GREP_STOP;
        }
        if (options->count_only) return 0;
        if (options->before_context || options->after_context) {
            if (print_before(stream) != 0) return GREP_WRITE;
            stream->after = options->after_context;
            stream->last_printed = stream->line_no;
        }
        if (found && (options->only_matching || options->color)) return print_matches(stream, line, length, match);
        return print_line(stream, line, length, stream->line_no, ':');
    }
    if (stream->after) {
        --stream->after;
        stream->last_printed = stream->line_no;
        return print_line(stream, line, length, stream->line_no, '-');
    }
    if (options->before_context) return remember_line(stream, line, length);
    return 0;
}

/* Literals never contain a newline. A bounded suffix is enough to catch
   split matches; validate the matching line for NUL before stopping. */
static int scan_literal_lines(int fd, GrepStream *stream, char *chunk) {
    size_t carry = 0, overlap = stream->options->literals.longest - 1U;
    int pending = 0;
    for (;;) {
        long got = platform_read(fd, chunk + carry, 65536);
        if (got < 0) return GREP_READ;
        if (!got) break;
        size_t length = carry + (size_t)got;
        size_t valid = rt_find_byte(chunk, length, 0);
        size_t pos = 0;
        while (pos < valid) {
            if (!pending) {
                GrepMatch match;
                if (!find_next_match(stream->options, chunk, valid, pos, &match)) break;
                pending = 1;
                pos = match.end;
            }
            if (pos < valid && chunk[pos] != '\n') pos += rt_find_byte(chunk + pos, valid - pos, '\n');
            if (pos == valid) break;
            ++stream->count;
            if (stream->options->quiet) return 0;
            pending = 0;
            ++pos;
        }
        if (valid < length) return GREP_BINARY;
        carry = pending ? 0 : (length - pos < overlap ? length - pos : overlap);
        if (carry) memmove(chunk, chunk + length - carry, carry);
    }
    if (pending) ++stream->count;
    return 0;
}

static int grep_stream(int fd, GrepStream *stream) {
    char chunk[65536 + 255];
    if ((stream->options->quiet || stream->options->count_only) && !stream->options->invert_match &&
        stream->options->literals.longest && stream->options->literals.longest <= 256)
        return scan_literal_lines(fd, stream, chunk);
    ToolByteBuffer carry = {0};
    const GrepOptions *options = stream->options;
    const LiteralSearch *search = &options->literals;
    int skip_records = search->longest && !options->invert_match && !options->show_line_no &&
                       !options->before_context && !options->after_context;
    int result = 0;
    long bytes;
    tool_array_init(&stream->before, sizeof(ToolByteBuffer));
    while ((bytes = platform_read(fd, chunk, 65536)) > 0) {
        size_t begin = 0U;
        int probe = skip_records && bytes >= 256;
        for (size_t i = 0; i < (size_t)bytes; ++i) {
            /* Once any split record is complete, skip whole records that
               cannot start a match. Keep the partial line for the next read. */
            if (probe && !carry.size) {
                probe = 0;
                size_t left = (size_t)bytes - i;
                size_t span = search->starts <= 1 ?
                    platform_grep_skip(chunk + i, left, search->first, 0) :
                    platform_grep_skip_set(chunk + i, left, search->initial);
                if (span >= 128U) {
                    size_t end = i + span;
                    while (end > i && chunk[end - 1U] != '\n') --end;
                    begin = i = end;
                    if (i == (size_t)bytes) break;
                }
            }
            i += platform_grep_skip(chunk + i, (size_t)bytes - i, '\n', 0);
            if (i == (size_t)bytes) break;
            if (!chunk[i]) {
                result = GREP_BINARY;
                goto done;
            }
            chunk[i] = '\0';
            if (carry.size) {
                if (tool_byte_buffer_append_text(&carry, chunk + begin, i - begin) != 0) {
                    result = GREP_MEMORY;
                    goto done;
                }
                result = handle_line(stream, (const char *)carry.data, carry.size);
                carry.size = 0U;
            } else {
                result = handle_line(stream, chunk + begin, i - begin);
            }
            if (result != 0) goto done;
            begin = i + 1U;
        }
        if (begin < (size_t)bytes && tool_byte_buffer_append_text(&carry, chunk + begin, (size_t)bytes - begin) != 0) {
            result = GREP_MEMORY;
            goto done;
        }
    }
    if (bytes < 0) result = GREP_READ;
    else if (carry.size) result = handle_line(stream, (const char *)carry.data, carry.size);
done:
    for (size_t i = 0; i < stream->before.count; ++i) tool_byte_buffer_free(tool_array_get(&stream->before, i));
    tool_array_free(&stream->before);
    tool_byte_buffer_free(&carry);
    return result == GREP_STOP ? 0 : result;
}

static int grep_file(const char *path, const GrepOptions *options, GrepOutput *output, int show_label,
                     unsigned long long *count) {
    GrepStream stream = {0};
    int fd, should_close, result;
    if (tool_open_input(path, &fd, &should_close) != 0) return GREP_OPEN;
    stream.options = options;
    stream.output = output;
    stream.label = rt_strcmp(path, "-") == 0 ? "(standard input)" : path;
    stream.show_label = show_label;
    result = grep_stream(fd, &stream);
    tool_close_input(fd, should_close);
    *count = stream.count;
    if (!result && output && options->count_only) {
        return print_count(&output->buffer, show_label ? stream.label : 0, stream.count);
    }
    return result;
}

static int grep_path(const char *path, const GrepOptions *options, GrepOutput *output,
                     int show_label, int *matched) {
    int directory = 0;
    if (rt_strcmp(path, "-") != 0 && platform_path_is_directory(path, &directory) == 0 && directory) {
        PlatformLightDirEntry *entries;
        size_t count = 0U, capacity = 64U;
        int error = 0;
        if (!options->recursive) {
            tool_write_error("grep", "is a directory: ", path);
            return GREP_READ;
        }
        for (;;) {
            entries = rt_malloc_array(capacity, sizeof(*entries));
            if (!entries) {
                report_error(GREP_MEMORY, path);
                return GREP_MEMORY;
            }
            int result = platform_collect_light_entries(path, 1, entries, capacity, &count, &directory);
            if (result == 0 && directory) break;
            rt_free(entries);
            if (result != PLATFORM_ENTRIES_FULL || capacity > (size_t)-1 / 2U) {
                tool_write_error("grep", "cannot list directory: ", path);
                return GREP_READ;
            }
            capacity *= 2U;
        }
        for (size_t i = 0; i < count; ++i) {
            char child[1024];
            const char *name = entries[i].name;
            if (rt_strcmp(name, ".") == 0 || rt_strcmp(name, "..") == 0) continue;
            if (tool_join_path(path, name, child, sizeof(child)) != 0) {
                tool_write_error("grep", "path too long under ", path);
                error = GREP_READ;
                continue;
            }
            int result = grep_path(child, options, output, 1, matched);
            if (result) error = result;
            if (result == GREP_WRITE || (options->quiet && *matched)) break;
        }
        rt_free(entries);
        return error;
    }
    unsigned long long count = 0ULL;
    int error = grep_file(path, options, output, show_label, &count);
    if (error) report_error(error, path);
    if (count) *matched = 1;
    return error;
}

typedef struct {
    unsigned long long count;
    int error;
} GrepCountResult;

typedef struct {
    const GrepOptions *options;
    char **paths;
    GrepCountResult *results;
} GrepCountBatch;

static int count_range(size_t start, size_t end, unsigned int worker_index, void *user_data) {
    GrepCountBatch *batch = user_data;
    (void)worker_index;
    for (size_t i = start; i < end; ++i) {
        GrepCountResult *result = &batch->results[i];
        result->error = grep_file(batch->paths[i], batch->options, 0, 1, &result->count);
    }
    return 0;
}

static int count_files(const GrepOptions *options, GrepOutput *output, size_t count, char **paths) {
    unsigned int workers = tool_worker_count_from_env("NEWOS_GREP_WORKERS", GREP_DEFAULT_MAX_WORKERS);
    GrepCountBatch batch = {options, paths, 0};
    RtTaskPool pool;
    int status = 1;
    if (workers == 1U) return GREP_SERIAL;
    for (size_t i = 0; i < count; ++i) {
        int directory;
        if (rt_strcmp(paths[i], "-") == 0 ||
            (platform_path_is_directory(paths[i], &directory) == 0 && directory)) return GREP_SERIAL;
    }
    batch.results = rt_malloc_array(count, sizeof(*batch.results));
    if (!batch.results) return GREP_SERIAL;
    if (workers > count) workers = (unsigned int)count;
    if (rt_task_pool_init(&pool, workers) != 0) {
        rt_free(batch.results);
        return GREP_SERIAL;
    }
    int result = rt_parallel_for(&pool, count, 1U, count_range, &batch);
    rt_task_pool_destroy(&pool);
    if (result != 0) {
        rt_free(batch.results);
        tool_write_error("grep", "parallel count failed", 0);
        return 2;
    }
    for (size_t i = 0; i < count; ++i) {
        GrepCountResult item = batch.results[i];
        if (item.error) {
            report_error(item.error, paths[i]);
            status = 2;
        } else if (print_count(&output->buffer, paths[i], item.count) != 0) {
            report_error(GREP_WRITE, 0);
            status = GREP_WRITE;
            break;
        } else if (item.count && status == 1) {
            status = 0;
        }
    }
    rt_free(batch.results);
    return status;
}

static int search(const GrepOptions *options, GrepOutput *output, int count, char **paths) {
    int matched = 0, error = 0;
    if (count > 1 && options->count_only && !options->recursive) {
        int status = count_files(options, output, (size_t)count, paths);
        if (status != GREP_SERIAL) return status;
    }
    for (int i = 0; i < count || i == 0; ++i) {
        const char *path = count ? paths[i] : "-";
        int result = grep_path(path, options, output, count > 1 || (count && options->recursive), &matched);
        if (options->quiet && matched) return 0;
        if (result) error = 1;
        if (result == GREP_WRITE) return GREP_WRITE;
    }
    return error ? 2 : !matched;
}

static int run_grep(int argc, char **argv, GrepOptions *options) {
    ToolOptState s;
    GrepOutput output;
    int color_mode = TOOL_COLOR_AUTO;
    int r;
    tool_opt_init(&s, argc, argv, tool_base_name(argv[0]), GREP_USAGE);
    while ((r = tool_opt_next(&s)) == TOOL_OPT_FLAG) {
        const char *flag = s.flag + 1;
        if (*flag == '-') {
            if (rt_strcmp(s.flag, "--color") == 0 || rt_strcmp(s.flag, "--colour") == 0) {
                color_mode = TOOL_COLOR_AUTO;
            } else if (rt_strncmp(s.flag, "--color=", 8U) == 0 || rt_strncmp(s.flag, "--colour=", 9U) == 0) {
                const char *value = rt_strncmp(s.flag, "--color=", 8U) == 0 ? s.flag + 8 : s.flag + 9;
                if (tool_parse_color_mode(value, &color_mode) != 0) goto usage;
            } else goto usage;
            tool_set_global_color_mode(color_mode);
            continue;
        }
        while (*flag) {
            char option = *flag++;
            switch (option) {
                case 'n': options->show_line_no = 1; break;
                case 'i': options->ignore_case = 1; break;
                case 'v': options->invert_match = 1; break;
                case 'r': case 'R': options->recursive = 1; break;
                case 'c': options->count_only = 1; break;
                case 'q': options->quiet = 1; break;
                case 'l': options->list_files = 1; break;
                case 'F': options->fixed_strings = 1; break;
                case 'E': options->fixed_strings = 0; options->extended_regex = 1; break;
                case 'o': options->only_matching = 1; break;
                case 'w': options->whole_word = 1; break;
                case 'e': case 'A': case 'B': case 'C': {
                    const char *value = flag;
                    unsigned long long number;
                    if (*flag) flag += rt_strlen(flag);
                    else {
                        if (tool_opt_require_value(&s) != 0) return 2;
                        value = s.value;
                    }
                    if (option == 'e') {
                        if (add_patterns(options, value) != 0) return 2;
                    } else {
                        if (tool_parse_uint_arg(value, &number, "grep", "context") != 0) return 2;
                        if (option != 'A') options->before_context = number;
                        if (option != 'B') options->after_context = number;
                    }
                    break;
                }
                default: goto usage;
            }
        }
    }
    if (r == TOOL_OPT_HELP) {
        tool_write_usage(argv[0], GREP_USAGE);
        return 0;
    }
    if (!options->patterns.count) {
        if (s.argi == argc) goto usage;
        if (add_patterns(options, argv[s.argi++]) != 0) return 2;
    }
    if (prepare_patterns(options) != 0) return 2;
    if (options->quiet) options->list_files = 0;
    if (options->quiet || options->list_files) options->count_only = 0;
    if (options->count_only || options->list_files || options->quiet) {
        options->before_context = options->after_context = 0ULL;
        options->only_matching = 0;
    } else {
        options->color = tool_should_use_color_fd(1, color_mode);
    }
    tool_output_buffer_init(&output.buffer, 1);
    output.printed_group = 0;
    r = search(options, &output, argc - s.argi, argv + s.argi);
    if (r == GREP_WRITE) return 2;
    if (tool_output_buffer_flush(&output.buffer) != 0) {
        report_error(GREP_WRITE, 0);
        return 2;
    }
    return r;
usage:
    tool_write_usage(argv[0], GREP_USAGE);
    return 2;
}

int main(int argc, char **argv) {
    GrepOptions options = {0};
    tool_array_init(&options.patterns, sizeof(GrepPattern));
    int status = run_grep(argc, argv, &options);
    rt_free(options.literals.nodes);
    for (size_t i = 0; i < options.patterns.count; ++i) {
        GrepPattern *pattern = tool_array_get(&options.patterns, i);
        tool_byte_buffer_free(&pattern->text);
        tool_byte_buffer_free(&pattern->normalized);
    }
    tool_array_free(&options.patterns);
    return status;
}
