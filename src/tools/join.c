#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef struct {
    const char *text;
    size_t length;
} Field;

typedef struct {
    int source;
    size_t index;
} Selection;

typedef struct {
    size_t key[2];
    int unpaired[2], only_unpaired, ignore_case, check_order;
    Field delimiter, empty;
    ToolArray selections;
} Options;

typedef struct {
    ToolByteBuffer line;
    ToolArray fields;
    Field key;
} Record;

typedef struct {
    ToolRecordReader reader;
    const char *path;
    int close_input;
    Record rows[2];
    Record *current;
} Input;

static Field field_at(const Record *row, size_t index) {
    if (!row || index >= row->fields.count) return (Field){"", 0};
    return ((const Field *)row->fields.data)[index];
}

static unsigned int folded(Field f, size_t *pos) {
    unsigned int cp = (unsigned char)f.text[*pos];
    if (cp < 128U) {
        ++*pos;
    } else {
        size_t start = *pos;
        if (rt_utf8_decode(f.text, f.length, pos, &cp)) {
            *pos = start + 1U;
            return 0x110000U + (unsigned char)f.text[start];
        }
    }
    return rt_unicode_simple_fold(cp);
}

static int compare(Field a, Field b, int ignore_case) {
    if (!ignore_case) {
        size_t n = a.length < b.length ? a.length : b.length;
        int cmp = memcmp(a.text, b.text, n);
        if (cmp) return cmp;
        return (a.length > b.length) - (a.length < b.length);
    }
    size_t i = 0, j = 0;
    while (i < a.length && j < b.length) {
        unsigned int x = folded(a, &i), y = folded(b, &j);
        if (x != y) return x < y ? -1 : 1;
    }
    return (i < a.length) - (j < b.length);
}

static int add_field(Record *row, size_t start, size_t end) {
    ToolArray *fields = &row->fields;
    Field *field = fields->count < fields->capacity ? &((Field *)fields->data)[fields->count++] :
                                                    tool_array_append(fields);
    if (!field) return -1;
    *field = (Field){(const char *)row->line.data + start, end - start};
    return 0;
}

static int split(Record *row, Field delim) {
    const char *s = (const char *)row->line.data;
    size_t n = row->line.size, start = 0;
    row->fields.count = 0;
    for (size_t i = 0; i < n;) {
        size_t step = 1;
        int separator;
        if (delim.length) {
            separator = s[i] == delim.text[0] && delim.length <= n - i &&
                        (delim.length == 1 || !memcmp(s + i, delim.text, delim.length));
            if (separator) step = delim.length;
        } else {
            separator = (unsigned char)s[i] < 128U ? tool_ascii_is_space(s[i]) :
                        tool_unicode_space_at(s, n, i, &step);
        }
        if (separator) {
            if ((delim.length || start < i) && add_field(row, start, i)) return -1;
            start = i + step;
        }
        i += step;
    }
    return delim.length || start < n ? add_field(row, start, n) : 0;
}

/* Keep the previous row valid for one lookahead. Return 1 for a repeated
   key, 0 for a new key or EOF, and -1 on error. */
static int advance(Input *in, const Options *opts, int side) {
    Record *previous = in->current;
    Record *next = previous == &in->rows[0] ? &in->rows[1] : &in->rows[0];
    int present;
    if (tool_record_reader_next_buffer(&in->reader, &next->line, &present) ||
        (present && split(next, opts->delimiter))) {
        tool_write_error("join", "cannot read ", in->path);
        return -1;
    }
    in->current = present ? next : 0;
    if (!present) return 0;
    next->key = field_at(next, opts->key[side]);
    if (!previous) return 0;
    int cmp = compare(previous->key, next->key, opts->ignore_case);
    if (cmp > 0 && opts->check_order) {
        tool_write_error("join", "input is not sorted: ", in->path);
        return -1;
    }
    return cmp == 0;
}

static int emit_field(ToolOutputBuffer *out, const Options *opts, Field f, int separate) {
    Field d = opts->delimiter;
    if (!d.length) d = (Field){" ", 1};
    if (separate && tool_output_buffer_write(out, d.text, d.length)) return -1;
    if (!f.length) f = opts->empty;
    return tool_output_buffer_write(out, f.text, f.length);
}

static int emit(ToolOutputBuffer *out, const Options *opts, const Record *left, const Record *right) {
    Field key = left ? left->key : right->key;
    if (opts->selections.count) {
        const Selection *list = (const Selection *)opts->selections.data;
        for (size_t i = 0; i < opts->selections.count; ++i) {
            Field value = list[i].source == 0 ? key :
                          field_at(list[i].source == 1 ? left : right, list[i].index);
            if (emit_field(out, opts, value, i != 0)) return -1;
        }
    } else {
        if (emit_field(out, opts, key, 0)) return -1;
        for (int side = 0; side < 2; ++side) {
            const Record *row = side ? right : left;
            if (!row) continue;
            const Field *fields = (const Field *)row->fields.data;
            for (size_t i = 0; i < row->fields.count; ++i)
                if (i != opts->key[side] && emit_field(out, opts, fields[i], 1)) return -1;
        }
    }
    return tool_output_buffer_write_char(out, '\n');
}

static void free_record(Record *row) {
    tool_byte_buffer_free(&row->line);
    tool_array_free(&row->fields);
}

static int merge(Input inputs[2], const Options *opts, ToolOutputBuffer *out) {
    Input *left = &inputs[0], *right = &inputs[1];
    ToolArray replay;
    tool_array_init(&replay, sizeof(Record));
    int status = 1;
    if (advance(left, opts, 0) < 0 || advance(right, opts, 1) < 0) goto done;
    while (left->current || right->current) {
        int cmp = !left->current ? 1 : !right->current ? -1 :
                  compare(left->current->key, right->current->key, opts->ignore_case);
        if (cmp) {
            int side = cmp > 0;
            if (opts->unpaired[side] && emit(out, opts, side ? 0 : left->current, side ? right->current : 0))
                goto write_error;
            if (advance(&inputs[side], opts, side) < 0) goto done;
            continue;
        }

        Record *first = left->current;
        int more_left = advance(left, opts, 0), more_right;
        if (more_left < 0) goto done;
        size_t saved = 0;
        do {
            Record *match = right->current;
            if (!opts->only_unpaired && emit(out, opts, first, match)) goto write_error;
            more_right = advance(right, opts, 1);
            if (more_right < 0) goto done;
            /* Only a duplicate left key needs the right run again. Swap its
               buffers into the cache so field pointers never need rebasing. */
            if (more_left && !opts->only_unpaired) {
                Record *slot = tool_array_get(&replay, saved);
                if (!slot) {
                    slot = tool_array_append(&replay);
                    if (!slot) {
                        tool_write_error("join", "out of memory", 0);
                        goto done;
                    }
                    tool_array_init(&slot->fields, sizeof(Field));
                }
                Record spare = *slot;
                *slot = *match;
                *match = spare;
                ++saved;
            }
        } while (more_right);
        while (more_left) {
            const Record *rows = (const Record *)replay.data;
            for (size_t i = 0; i < saved; ++i)
                if (emit(out, opts, left->current, &rows[i])) goto write_error;
            more_left = advance(left, opts, 0);
            if (more_left < 0) goto done;
        }
    }
    if (tool_output_buffer_flush(out)) goto write_error;
    status = 0;
    goto done;
write_error:
    tool_write_error("join", "write error", 0);
done:
    for (size_t i = 0; i < replay.count; ++i) free_record(tool_array_get(&replay, i));
    tool_array_free(&replay);
    return status;
}

static int join_files(char **paths, const Options *opts) {
    Input inputs[2];
    ToolOutputBuffer out;
    int opened = 0, status = 1;
    if (tool_path_is_dash(paths[0]) && tool_path_is_dash(paths[1])) {
        tool_write_error("join", "stdin specified twice", 0);
        return 1;
    }
    for (; opened < 2; ++opened) {
        Input *in = &inputs[opened];
        int fd;
        in->path = paths[opened];
        if (tool_open_input(in->path, &fd, &in->close_input)) {
            tool_write_error("join", "cannot open ", in->path);
            goto done;
        }
        tool_record_reader_init(&in->reader, fd, '\n');
        in->current = 0;
        for (int i = 0; i < 2; ++i) {
            tool_byte_buffer_init(&in->rows[i].line);
            tool_array_init(&in->rows[i].fields, sizeof(Field));
        }
    }
    tool_output_buffer_init(&out, 1);
    status = merge(inputs, opts, &out);
done:
    for (int i = 0; i < opened; ++i) {
        tool_close_input(inputs[i].reader.fd, inputs[i].close_input);
        free_record(&inputs[i].rows[0]);
        free_record(&inputs[i].rows[1]);
    }
    return status;
}

static int parse_field(const char **cursor, size_t *index) {
    const char *p = *cursor;
    size_t n = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (n > ((size_t)-1 - digit) / 10U) return -1;
        n = n * 10U + digit;
    }
    if (!n) return -1;
    *cursor = p;
    *index = n - 1U;
    return 0;
}

static int parse_list(ToolArray *list, const char *p) {
    size_t initial = list->count;
    while (*p) {
        if (*p == ',' || rt_is_space(*p)) { ++p; continue; }
        Selection *field = tool_array_append(list);
        if (!field) return -1;
        field->source = *p++ - '0';
        if (field->source != 0) {
            if ((field->source != 1 && field->source != 2) || *p++ != '.' ||
                parse_field(&p, &field->index)) return -1;
        }
        if (*p && *p != ',' && !rt_is_space(*p)) return -1;
    }
    return list->count == initial ? -1 : 0;
}

int main(int argc, char **argv) {
    Options opts = {0};
    int i = 1, status = 1;
    opts.check_order = 1;
    tool_array_init(&opts.selections, sizeof(Selection));
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--help")) { status = 0; goto usage; }
        if (!rt_strcmp(arg, "-i") || !rt_strcmp(arg, "--ignore-case")) { opts.ignore_case = 1; continue; }
        if (!rt_strcmp(arg, "--nocheck-order")) { opts.check_order = 0; continue; }
        if (!arg[2] && i == argc) goto usage;
        const char *value = arg[2] ? arg + 2 : argv[i++];
        char flag = arg[1];
        if (flag == 'a' || flag == 'v') {
            if ((*value != '1' && *value != '2') || value[1]) goto usage;
            opts.unpaired[*value - '1'] = 1;
            if (flag == 'v') opts.only_unpaired = 1;
        } else if (flag == '1' || flag == '2' || flag == 'j') {
            size_t index;
            if (parse_field(&value, &index) || *value) goto usage;
            if (flag != '2') opts.key[0] = index;
            if (flag != '1') opts.key[1] = index;
        } else if (flag == 't') {
            if (!rt_strcmp(value, "\\t")) value = "\t";
            size_t n = rt_strlen(value), end = 0;
            unsigned int cp;
            if (n != 1 && (rt_utf8_decode(value, n, &end, &cp) || end != n)) goto usage;
            opts.delimiter = (Field){value, n};
        } else if (flag == 'e') {
            opts.empty = (Field){value, rt_strlen(value)};
        } else if (flag == 'o') {
            if (parse_list(&opts.selections, value)) goto usage;
        } else goto usage;
    }
    if (argc - i != 2) goto usage;
    status = join_files(argv + i, &opts);
    goto done;
usage:
    tool_write_usage("join", "[-i] [--nocheck-order] [-a N] [-v N] [-1 N] [-2 N] [-j N] [-t C] [-e STR] [-o LIST] FILE1 FILE2");
done:
    tool_array_free(&opts.selections);
    return status;
}
