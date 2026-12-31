#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef struct {
    ToolByteBuffer text;
    size_t first, installed, current, version;
    int valid;
} Undo;

typedef struct {
    ToolByteBuffer text;
    ToolArray starts;
    size_t current, version, saved, serial;
    Undo undo;
    char *path;
    int silent;
} Editor;

typedef struct {
    ToolRegexPattern pattern;
    const char *replacement;
    int global;
} Substitution;

/* Internal ranges are zero-based and half-open. Lines include their LF. */
static size_t offset(const Editor *ed, size_t line) {
    return line == ed->starts.count ? ed->text.size : ((size_t *)ed->starts.data)[line];
}

static int read_file(const char *path, ToolByteBuffer *text, size_t *bytes) {
    if (tool_read_all_input(path, &text->data, &text->size)) return -1;
    text->capacity = text->size;
    *bytes = text->size;
    for (size_t i = 0; i < text->size; ++i) if (!text->data[i]) return -1;
    if (text->size && text->data[text->size - 1U] != '\n') return tool_byte_buffer_append_char(text, '\n');
    return 0;
}

static size_t line_count(const ToolByteBuffer *text) {
    size_t count = 0;
    for (size_t i = 0; i < text->size; ++i) count += text->data[i] == '\n';
    return count;
}

static void index_lines(Editor *ed, size_t first, size_t start, size_t length) {
    size_t *starts = (size_t *)ed->starts.data;
    size_t pos = start;
    for (size_t i = start; i < start + length; ++i) {
        if (ed->text.data[i] != '\n') continue;
        starts[first++] = pos;
        pos = i + 1U;
    }
}

/* Stage the displaced range and reserve all storage before changing the
   document. Undo uses the same splice, so another u redoes the change. */
static int splice(Editor *ed, size_t first, size_t end, const ToolByteBuffer *insert, int undoing) {
    size_t start = offset(ed, first), stop = offset(ed, end), removed = stop - start;
    size_t added = line_count(insert), tail = ed->starts.count - end;
    if (insert->size > (size_t)-1 - (ed->text.size - removed) ||
        added > (size_t)-1 - (first + tail)) return -1;
    size_t size = ed->text.size - removed + insert->size;
    size_t count = first + added + tail;
    if (tool_byte_buffer_reserve(&ed->text, size) || tool_array_reserve(&ed->starts, count)) return -1;
    Undo previous = {0};
    if (removed && tool_byte_buffer_append(&previous.text, ed->text.data + start, removed)) return -1;
    previous.first = first;
    previous.installed = added;
    previous.current = ed->current;
    previous.version = ed->version;
    previous.valid = 1;
    if (tail) {
        size_t *starts = (size_t *)ed->starts.data;
        if (removed != insert->size)
            memmove(ed->text.data + start + insert->size, ed->text.data + stop, ed->text.size - stop);
        if (first + added != end)
            memmove(starts + first + added, starts + end, tail * sizeof(*starts));
        if (removed != insert->size)
            for (size_t i = first + added; i < count; ++i) starts[i] = starts[i] - removed + insert->size;
    }
    if (insert->size) memcpy(ed->text.data + start, insert->data, insert->size);
    index_lines(ed, first, start, insert->size);
    ed->starts.count = count;
    ed->text.size = size;
    ed->current = undoing ? ed->undo.current : first + (added ? added : tail != 0);
    ed->version = undoing ? ed->undo.version : ++ed->serial;
    tool_byte_buffer_free(&ed->undo.text);
    ed->undo = previous;
    return 0;
}

static void spaces(char **p) {
    while (**p == ' ' || **p == '\t') ++*p;
}

static int decimal(char **p, size_t *value) {
    size_t n = 0;
    if (!tool_ascii_is_digit(**p)) return 0;
    do {
        unsigned int digit = (unsigned int)(*(*p)++ - '0');
        if (n > ((size_t)-1 - digit) / 10U) return -1;
        n = n * 10U + digit;
    } while (tool_ascii_is_digit(**p));
    *value = n;
    return 1;
}

static int address(char **p, const Editor *ed, size_t *value) {
    spaces(p);
    size_t n = ed->current;
    if (**p == '.' || **p == '$') {
        if (*(*p)++ == '$') n = ed->starts.count;
    } else if (**p != '+' && **p != '-') {
        int status = decimal(p, &n);
        if (status <= 0) return status;
    }
    while (**p == '+' || **p == '-') {
        int minus = *(*p)++ == '-';
        size_t step = 1;
        if (decimal(p, &step) < 0 || step > (minus ? n : (size_t)-1 - n)) return -1;
        n = minus ? n - step : n + step;
    }
    if (n > ed->starts.count) return -1;
    *value = n;
    return 1;
}

static int range(char **p, const Editor *ed, size_t *first, size_t *last) {
    spaces(p);
    if (**p == '%') {
        ++*p;
        *first = 1;
        *last = ed->starts.count;
        return 1;
    }
    int found = address(p, ed, first);
    if (found < 0) return -1;
    *last = *first;
    spaces(p);
    if (**p != ',') return found;
    ++*p;
    spaces(p);
    if (!found) *first = 1;
    if (**p == '~') {
        size_t step;
        ++*p;
        if (decimal(p, &step) != 1 || !step || !*first || *first > ed->starts.count) return -1;
        size_t delta = (step - *first % step) % step;
        *last = delta > ed->starts.count - *first ? ed->starts.count : *first + delta;
    } else {
        found = address(p, ed, last);
        if (found < 0) return -1;
        if (!found) *last = ed->starts.count;
    }
    return !*first || *first > *last ? -1 : 1;
}

static int print_line(ToolOutputBuffer *out, const Editor *ed, size_t i, char op) {
    size_t start = offset(ed, i), n = offset(ed, i + 1U) - start;
    const char *line = (const char *)ed->text.data + start;
    if (op == 'n' && (tool_output_buffer_write_uint(out, i + 1U) || tool_output_buffer_write_char(out, '\t')))
        return -1;
    if (op == 'l') {
        if (tool_write_visible(1, line, n - 1U) || rt_write_line(1, "$")) return -1;
        return 0;
    }
    return tool_output_buffer_write(out, line, n);
}

static int write_range(const Editor *ed, size_t first, size_t end, int fd) {
    size_t start = offset(ed, first), n = offset(ed, end) - start;
    return n ? rt_write_all(fd, ed->text.data + start, n) : 0;
}

static int print_range(Editor *ed, size_t first, size_t end, char op) {
    if (op == 'p') {
        if (write_range(ed, first, end, 1)) return -1;
    } else {
        ToolOutputBuffer out;
        tool_output_buffer_init(&out, 1);
        for (size_t i = first; i < end; ++i)
            if (print_line(&out, ed, i, op)) return -1;
        if (tool_output_buffer_flush(&out)) return -1;
    }
    ed->current = end;
    return 0;
}

static char *delimited(char **p, char delimiter) {
    char *start = *p, *dest = start;
    while (**p && **p != delimiter) {
        if (**p == '\\' && (*p)[1]) {
            ++*p;
            if (**p != delimiter) *dest++ = '\\';
        }
        *dest++ = *(*p)++;
    }
    if (!**p) return 0;
    ++*p;
    *dest = 0;
    return start;
}

static int substitution(char *expr, Substitution *sub) {
    char delim = *expr++;
    if (!delim) return -1;
    char *pattern = delimited(&expr, delim);
    if (!pattern || !*pattern || tool_regex_prepare_ex(&sub->pattern, pattern, 0, 1, 0)) return -1;
    sub->replacement = delimited(&expr, delim);
    if (!sub->replacement) return -1;
    sub->global = *expr == 'g';
    return expr[sub->global] ? -1 : 0;
}

static int replace(const Substitution *sub, const char *line, size_t length, ToolByteBuffer *scratch) {
    int changed;
    if (tool_byte_buffer_reserve(scratch, length + 1U)) return -1;
    for (;;) {
        int rc = tool_regex_replace_prepared(&sub->pattern, sub->replacement, line, sub->global,
                                            (char *)scratch->data, scratch->capacity, &changed, &scratch->size);
        if (!rc) return changed;
        if (rc != TOOL_REGEX_OUTPUT_FULL || scratch->capacity > (size_t)-1 / 2U ||
            tool_byte_buffer_reserve(scratch, scratch->capacity * 2U)) return -1;
    }
}

static int edit_range(Editor *ed, size_t first, size_t end, char *expr) {
    ToolRegexPattern select;
    Substitution sub;
    int global = *expr == 'g';
    if (global) {
        char delimiter = *++expr;
        if (!delimiter) return -1;
        ++expr;
        char *pattern = delimited(&expr, delimiter);
        if (!pattern || !*pattern || tool_regex_prepare_ex(&select, pattern, 0, 1, 0)) return -1;
        spaces(&expr);
    }
    char op = *expr ? *expr : 'p';
    if (op == 's') {
        if (substitution(expr + 1, &sub)) return -1;
    } else if (!tool_contains_char("pnd", op) || (*expr && expr[1])) return -1;

    ToolByteBuffer staged = {0}, scratch = {0};
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, 1);
    size_t current = ed->current, deleted = 0, copy_from = offset(ed, first);
    int modified = 0, result = -1;
    for (size_t i = first; i < end; ++i) {
        size_t start = offset(ed, i), stop = offset(ed, i + 1U), a, b;
        char *line = (char *)ed->text.data + start;
        ed->text.data[stop - 1U] = 0;
        int match = global ? tool_regex_search_prepared(&select, line, 0, &a, &b) : 1;
        if (match > 0 && op == 's') match = replace(&sub, line, stop - start - 1U, &scratch);
        ed->text.data[stop - 1U] = '\n';
        if (match < 0) goto done;
        if (!match) continue;
        if (op == 'p' || op == 'n') {
            if (print_line(&out, ed, i, op)) goto done;
            current = i + 1U;
            continue;
        }
        if (tool_byte_buffer_append(&staged, ed->text.data + copy_from, start - copy_from)) goto done;
        if (op == 's') {
            if (tool_byte_buffer_append(&staged, scratch.data, scratch.size) ||
                tool_byte_buffer_append_char(&staged, '\n')) goto done;
            current = i + 1U;
        } else current = i + 1U - deleted++;
        modified = 1;
        copy_from = stop;
    }
    if (tool_output_buffer_flush(&out)) goto done;
    if (modified) {
        size_t original_count = ed->starts.count;
        if (tool_byte_buffer_append(&staged, ed->text.data + copy_from, offset(ed, end) - copy_from) ||
            splice(ed, first, end, &staged, 0)) goto done;
        if (op == 's') current += ed->starts.count - original_count;
    } else if (!global) goto done;
    ed->current = current > ed->starts.count ? ed->starts.count : current;
    result = 0;
done:
    tool_byte_buffer_free(&staged);
    tool_byte_buffer_free(&scratch);
    return result;
}

static int input_lines(ToolRecordReader *reader, ToolByteBuffer *text) {
    ToolByteBuffer line = {0};
    int result = -1;
    for (;;) {
        int more;
        if (tool_record_reader_next_buffer(reader, &line, &more) || !more || rt_strlen((char *)line.data) != line.size)
            break;
        if (line.size == 1U && *line.data == '.') { result = 0; break; }
        if (tool_byte_buffer_append(text, line.data, line.size) || tool_byte_buffer_append_char(text, '\n')) break;
    }
    tool_byte_buffer_free(&line);
    return result;
}

static int print_number(size_t value) {
    return rt_write_uint(1, value) || rt_write_char(1, '\n') ? -1 : 0;
}

static int file_command(Editor *ed, size_t first, size_t end, char op, const char *path) {
    if (!path || !*path) return -1;
    size_t bytes = 0;
    int full = !first && end == ed->starts.count;
    char *new_path = 0;
    if ((!ed->path || (op == 'w' && full)) && path != ed->path) {
        size_t n = rt_strlen(path) + 1U;
        new_path = rt_malloc(n);
        if (!new_path) return -1;
        memcpy(new_path, path, n);
    }
    int result = -1;
    if (op == 'r') {
        ToolByteBuffer text = {0};
        result = read_file(path, &text, &bytes);
        if (!result && text.size) result = splice(ed, end, end, &text, 0);
        tool_byte_buffer_free(&text);
    } else {
        int fd = platform_open_write(path, 0644U);
        if (fd >= 0) {
            bytes = offset(ed, end) - offset(ed, first);
            result = write_range(ed, first, end, fd);
            if (platform_close(fd)) result = -1;
            if (!result && full) ed->saved = ed->version;
        }
    }
    if (result) { rt_free(new_path); return -1; }
    if (new_path) { rt_free(ed->path); ed->path = new_path; }
    return ed->silent ? 0 : print_number(bytes);
}

enum { QUIT = 1, WARN = 2 };

static int command(Editor *ed, ToolRecordReader *reader, char *p, int warned) {
    size_t first = 0, last = 0, count = ed->starts.count;
    int addressed = range(&p, ed, &first, &last);
    if (addressed < 0) return -1;
    spaces(&p);
    char op = *p;
    if (!op) {
        if (!addressed) last = ed->current + 1U;
        return !last || last > count ? -1 : print_range(ed, last - 1U, last, 'p');
    }
    if (op != 's' && op != 'g' && op != 'r' && op != 'w' && p[1]) return -1;
    if (op == 'q' || op == 'Q') {
        if (addressed) return -1;
        return op == 'q' && !warned && ed->saved != ed->version ? WARN : QUIT;
    }
    if (op == 'u') {
        if (addressed || !ed->undo.valid) return -1;
        return splice(ed, ed->undo.first, ed->undo.first + ed->undo.installed, &ed->undo.text, 1);
    }
    if (op == '=') return print_number(addressed ? last : count);
    if (op == 'H') return rt_write_line(1, "p n l a i c d s g r u w = q Q");
    if (!addressed) {
        if (op == 'g' || op == 'w' || op == 'r') { first = 1; last = count; }
        else first = last = ed->current;
    }
    if (op == 'r' || op == 'w') {
        if (p[1] && p[1] != ' ' && p[1] != '\t') return -1;
        if (op == 'w' && addressed && (!first || first > last)) return -1;
        ++p;
        spaces(&p);
        return file_command(ed, op == 'w' ? first - 1U : last, last, op, *p ? p : ed->path);
    }
    if (op == 'a' || op == 'i' || op == 'c') {
        if ((op == 'c' && (!first || first > last)) || (op == 'i' && addressed && !first)) return -1;
        size_t at = op == 'a' ? last : first ? first - 1U : 0;
        ToolByteBuffer text = {0};
        int result = input_lines(reader, &text);
        if (!result && (text.size || op == 'c')) result = splice(ed, at, op == 'c' ? last : at, &text, 0);
        tool_byte_buffer_free(&text);
        return result;
    }
    if (!first || first > last || last > count) return -1;
    if (op == 'p' || op == 'n' || op == 'l') return print_range(ed, first - 1U, last, op);
    if (op == 'd') {
        ToolByteBuffer empty = {0};
        return splice(ed, first - 1U, last, &empty, 0);
    }
    if (op == 's' || op == 'g') return edit_range(ed, first - 1U, last, p);
    return -1;
}

int main(int argc, char **argv) {
    Editor ed = {0};
    ToolRecordReader reader;
    ToolByteBuffer line = {0};
    int arg = 1, status = 0, warned = 0;
    if (arg < argc && !rt_strcmp(argv[arg], "-s")) { ed.silent = 1; ++arg; }
    if (arg < argc && !rt_strcmp(argv[arg], "--")) ++arg;
    else if (arg < argc && argv[arg][0] == '-') {
        tool_write_usage("ed", "[-s] [FILE]");
        return rt_strcmp(argv[arg], "--help") != 0;
    }
    if (argc - arg > 1) { tool_write_usage("ed", "[-s] [FILE]"); return 1; }
    tool_array_init(&ed.starts, sizeof(size_t));
    if (arg < argc) {
        size_t n = rt_strlen(argv[arg]) + 1U, bytes;
        ed.path = rt_malloc(n);
        if (!ed.path || read_file(argv[arg], &ed.text, &bytes)) {
            tool_write_error("ed", "cannot load ", argv[arg]);
            status = 1;
            goto done;
        }
        size_t count = line_count(&ed.text);
        if (tool_array_reserve(&ed.starts, count)) {
            tool_write_error("ed", "cannot index ", argv[arg]);
            status = 1;
            goto done;
        }
        memcpy(ed.path, argv[arg], n);
        ed.current = ed.starts.count = count;
        index_lines(&ed, 0, 0, ed.text.size);
    }
    tool_record_reader_init(&reader, 0, '\n');
    for (;;) {
        int more;
        if (tool_record_reader_next_buffer(&reader, &line, &more) ||
            (more && rt_strlen((char *)line.data) != line.size)) {
            tool_write_error("ed", "invalid command input or read error", 0);
            status = 1;
            break;
        }
        if (!more) {
            if (ed.version != ed.saved) {
                if (!warned) rt_write_line(2, "?");
                status = 1;
            }
            break;
        }
        rt_trim_newline((char *)line.data);
        int result = command(&ed, &reader, (char *)line.data, warned);
        if (result == QUIT) break;
        warned = result == WARN;
        if (result) {
            rt_write_line(2, "?");
            if (!warned) status = 1;
        }
    }
done:
    tool_byte_buffer_free(&line);
    tool_byte_buffer_free(&ed.text);
    tool_byte_buffer_free(&ed.undo.text);
    tool_array_free(&ed.starts);
    rt_free(ed.path);
    return status;
}
