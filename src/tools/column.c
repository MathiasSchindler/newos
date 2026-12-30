#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

typedef struct {
    char *separators, *output;
    size_t limit;
    unsigned int ambiguous;
    int table, transpose;
} Options;

typedef struct {
    size_t offset, length, width;
    int contextual;
} Cell;

typedef struct { size_t first, count; } Row;
typedef struct {
    ToolByteBuffer data;
    ToolArray cells, rows;
    size_t widest, most;
} Table;

/* Measure at the actual cursor position when a tab or cursor control is
   present. Clipping stops before a whole grapheme, not a partial glyph. */
static size_t fit(const char *text, size_t length, size_t *column, size_t limit, unsigned int ambiguous) {
    size_t i = 0, width = *column;
    while (i < length) {
        unsigned char ch = (unsigned char)text[i];
        size_t next = i + 1U, advance = 0;
        if (ch >= ' ' && ch < 127U && (next == length || (unsigned char)text[next] < 128U)) advance = 1;
        else if (ch == '\t') advance = 8U - width % 8U;
        else if (ch == '\r') width = 0;
        else if (ch == '\b') { if (width) --width; }
        else {
            RtGraphemeCluster cluster;
            if (rt_text_next_cluster(text, length, i, ambiguous, &cluster)) break;
            advance = cluster.display_width;
            next = cluster.end;
        }
        if (advance > limit - width) break;
        width += advance;
        i = next;
    }
    *column = width;
    return i;
}

static Cell measure(const char *text, size_t length, unsigned int ambiguous) {
    Cell cell = {0, length, 0, 0};
    size_t i = 0;
    while (i < length && (unsigned char)text[i] >= ' ' && (unsigned char)text[i] < 127U) ++i;
    if (i == length) cell.width = length;
    else {
        for (; i < length; ++i)
            if (text[i] == '\t' || text[i] == '\r' || text[i] == '\b') cell.contextual = 1;
        fit(text, length, &cell.width, (size_t)-1, ambiguous);
    }
    return cell;
}

static int add_cell(Table *table, const char *text, size_t n, const Options *opt) {
    Cell *cell = tool_array_append(&table->cells);
    if (!cell) return -1;
    *cell = measure(text, n, opt->ambiguous);
    cell->offset = table->data.size;
    if (cell->width > table->widest) table->widest = cell->width;
    return tool_byte_buffer_append(&table->data, text, n);
}

static int split(Table *table, const char *line, size_t length, const Options *opt) {
    size_t first = table->cells.count, start = 0;
    const char *sep = opt->separators;
    for (size_t pos = 0; pos < length;) {
        unsigned char ch = (unsigned char)line[pos];
        size_t step = 1;
        int split_here;
        if (ch == '\033') {
            RtTextSegment escape;
            if (rt_text_next_segment(line, length, pos, &escape)) return -1;
            pos = escape.end;
            continue;
        }
        if (!sep) {
            split_here = ch < 128U ? tool_ascii_is_space((char)ch) :
                         tool_unicode_space_at(line, length, pos, &step);
        } else if (ch < 128U) split_here = tool_contains_char(sep, (char)ch);
        else {
            unsigned int cp;
            size_t end = pos;
            split_here = 0;
            if (!rt_utf8_decode(line, length, &end, &cp)) {
                step = end - pos;
                for (const char *p = sep; *p; ++p)
                    if (!rt_strncmp(p, line + pos, step)) { split_here = 1; break; }
            }
        }
        if (split_here) {
            if ((sep || pos > start) && add_cell(table, line + start, pos - start, opt)) return -1;
            start = pos + step;
        }
        pos += step;
    }
    if ((sep || length > start) && add_cell(table, line + start, length - start, opt)) return -1;
    if (opt->table) {
        Row *row = tool_array_append(&table->rows);
        if (!row) return -1;
        row->first = first;
        row->count = table->cells.count - first;
        if (row->count > table->most) table->most = row->count;
    }
    return 0;
}

static int collect(Table *table, const char *path, const Options *opt) {
    int fd, close_input;
    if (tool_open_input(path, &fd, &close_input)) {
        tool_write_error("column", "cannot open ", path);
        return 1;
    }
    ToolRecordReader reader;
    ToolByteBuffer line = {0};
    const char *error = 0;
    tool_record_reader_init(&reader, fd, '\n');
    for (;;) {
        int more;
        if (tool_record_reader_next_buffer(&reader, &line, &more)) { error = "cannot read "; break; }
        if (!more) break;
        if (rt_strlen((char *)line.data) != line.size) { error = "NUL in input: "; break; }
        if (split(table, (char *)line.data, line.size, opt)) { error = "cannot store row from "; break; }
    }
    tool_byte_buffer_free(&line);
    tool_close_input(fd, close_input);
    if (error) tool_write_error("column", error, path);
    return error ? -1 : 0;
}

static int render(const Table *table, const Options *opt) {
    const char *sep = opt->output ? opt->output : "  ";
    Cell separator = measure(sep, rt_strlen(sep), opt->ambiguous);
    const Cell *cells = (const Cell *)table->cells.data;
    const Row *rows = (const Row *)table->rows.data;
    size_t height = table->rows.count, columns = table->most;
    size_t limit = opt->limit ? opt->limit : (size_t)-1;
    size_t *widths = 0;
    if (opt->table) {
        if (opt->transpose) { height = table->most; columns = table->rows.count; }
        if (columns) {
            widths = rt_malloc_array(columns, sizeof(*widths));
            if (!widths) { tool_write_error("column", "out of memory", 0); return 1; }
            rt_memset(widths, 0, columns * sizeof(*widths));
        }
        for (size_t i = 0; i < table->rows.count; ++i) {
            for (size_t j = 0; j < rows[i].count; ++j) {
                size_t column = opt->transpose ? i : j;
                size_t width = cells[rows[i].first + j].width;
                if (width > widths[column]) widths[column] = width;
            }
        }
    } else {
        unsigned int lines, cols;
        if (!opt->limit) limit = !platform_get_terminal_size(1, &lines, &cols) && cols ? cols : 80U;
        size_t stride = table->widest + separator.width;
        columns = table->cells.count;
        if (stride && columns) {
            size_t extra = table->widest < limit ? (limit - table->widest) / stride : 0;
            if (extra < columns) columns = extra + 1U;
        }
        height = columns ? 1U + (table->cells.count - 1U) / columns : 0U;
    }

    ToolOutputBuffer out;
    tool_output_buffer_init(&out, 1);
    for (size_t i = 0; i < height; ++i) {
        size_t count = columns, used = 0;
        if (!opt->table) {
            if (opt->transpose) count = 1U + (table->cells.count - i - 1U) / height;
            else if (count > table->cells.count - i * columns) count = table->cells.count - i * columns;
        } else if (!opt->transpose) count = rows[i].count;
        else while (count && rows[count - 1U].count <= i) --count;

        for (size_t j = 0; j < count; ++j) {
            const Cell *cell = 0;
            if (!opt->table) cell = &cells[opt->transpose ? j * height + i : i * columns + j];
            else if (!opt->transpose) cell = &cells[rows[i].first + j];
            else if (i < rows[j].count) cell = &cells[rows[j].first + i];
            if (j) {
                if (used == limit) break;
                if (separator.contextual) {
                    if (fit(sep, separator.length, &used, limit, opt->ambiguous) != separator.length) break;
                } else {
                    if (separator.width > limit - used) break;
                    used += separator.width;
                }
                if (tool_output_buffer_write(&out, sep, separator.length)) goto failed;
            }
            size_t start = used;
            if (cell && cell->length) {
                const char *text = (const char *)table->data.data + cell->offset;
                size_t n = cell->length;
                if (cell->contextual || cell->width > limit - used)
                    n = fit(text, n, &used, limit, opt->ambiguous);
                else used += cell->width;
                if (tool_output_buffer_write(&out, text, n)) goto failed;
                if (n < cell->length) break;
            }
            if (j + 1U < count) {
                size_t width = widths ? widths[j] : table->widest;
                size_t occupied = used > start ? used - start : 0;
                size_t padding = width > occupied ? width - occupied : 0;
                if (padding > limit - used) padding = limit - used;
                if (padding && tool_format_pad(&out, ' ', padding)) goto failed;
                used += padding;
            }
        }
        if (tool_output_buffer_write_char(&out, '\n')) goto failed;
    }
    if (tool_output_buffer_flush(&out)) goto failed;
    rt_free(widths);
    return 0;
failed:
    rt_free(widths);
    tool_write_error("column", "write error", 0);
    return 1;
}

static int separator(char **dest, const char *arg) {
    size_t size = rt_strlen(arg) + 1U, length;
    char *text = rt_malloc(size);
    if (!text || tool_parse_escaped_string(arg, text, size, &length) || rt_strlen(text) != length ||
        rt_utf8_validate(text, length)) {
        rt_free(text);
        return -1;
    }
    rt_free(*dest);
    *dest = text;
    return 0;
}

int main(int argc, char **argv) {
    Options opt = {0};
    Table table = {0};
    int i = 1, status = 0;
    opt.ambiguous = tool_unicode_ambiguous_width();
    tool_array_init(&table.cells, sizeof(Cell));
    tool_array_init(&table.rows, sizeof(Row));
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *arg = argv[i++];
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--help")) goto usage;
        const char *p = arg + 1;
        while (*p) {
            char flag = *p++;
            if (flag == 't') opt.table = 1;
            else if (flag == 'x') opt.transpose = 1;
            else {
                const char *value = *p ? p : i < argc ? argv[i++] : 0;
                if (!value) goto invalid;
                if (flag == 'c') {
                    unsigned long long width;
                    if (rt_parse_uint(value, &width) || !width || width > (size_t)-1) goto invalid;
                    opt.limit = (size_t)width;
                } else if (flag == 's' || flag == 'o') {
                    if (separator(flag == 's' ? &opt.separators : &opt.output, value)) goto invalid;
                } else goto invalid;
                break;
            }
        }
    }
    if (opt.separators && !*opt.separators) { rt_free(opt.separators); opt.separators = 0; }
    do {
        int result = collect(&table, i < argc ? argv[i++] : "-", &opt);
        if (result) status = 1;
        if (result < 0) goto done;
    } while (i < argc);
    if (render(&table, &opt)) status = 1;
    goto done;
invalid:
    status = 1;
usage:
    tool_write_usage("column", "[-t] [-x] [-s SEP] [-o OUTSEP] [-c WIDTH] [FILE ...]");
done:
    rt_free(opt.separators);
    rt_free(opt.output);
    tool_byte_buffer_free(&table.data);
    tool_array_free(&table.cells);
    tool_array_free(&table.rows);
    return status;
}
