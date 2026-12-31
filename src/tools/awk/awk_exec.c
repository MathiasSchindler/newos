#include "awk_impl.h"
#include "math/math.h"
#include <limits.h>

static int split_fields(AwkState *s);

static AwkText buffer_text(const ToolByteBuffer *b) {
    return (AwkText){b->data ? (const char *)b->data : "", b->size};
}

static AwkText string_text(const char *s) {
    return (AwkText){s, rt_strlen(s)};
}

static int store(ToolByteBuffer *buffer, AwkText text) {
    if (text.data == (const char *)buffer->data) return 0;
    buffer->size = 0;
    return tool_byte_buffer_append_text(buffer, text.data, text.length);
}

static const char *terminated(AwkState *s, AwkText text) {
    if (!text.data[text.length]) return text.data;
    if (store(&s->scratch, text)) { s->error = "out of memory"; return ""; }
    return (const char *)s->scratch.data;
}

AwkVariable *awk_variable(AwkState *s, const char *name) {
    for (size_t i = 0; i < s->variable_count; ++i)
        if (!rt_strcmp(s->variables[i].name, name)) return &s->variables[i];
    if (s->variable_count == AWK_MAX_VARIABLES) return 0;
    size_t size = rt_strlen(name) + 1U;
    char *copy = rt_arena_alloc(&s->program, size);
    if (!copy) return 0;
    memcpy(copy, name, size);
    AwkVariable *v = &s->variables[s->variable_count++];
    v->name = copy;
    return v;
}

static int assign(AwkVariable *v, AwkValue value) {
    if (value.kind == INPUT || value.kind == STRING) {
        if (store(&v->storage, value.text)) return -1;
        value.text = buffer_text(&v->storage);
    }
    v->value = value;
    return 0;
}

int awk_assign_variable(AwkState *s, const char *name, AwkText value) {
    if (!rt_strcmp(name, "FS")) {
        if (s->pending_fields && split_fields(s)) return -1;
        if (store(&s->fs, value)) return -1;
        if (value.length > 1U) return tool_regex_prepare(&s->field_pattern, (const char *)s->fs.data);
        return 0;
    }
    if (!rt_strcmp(name, "OFS")) return store(&s->ofs, value);
    if (!rt_strcmp(name, "RS")) return store(&s->rs, value);
    if (!rt_strcmp(name, "ORS")) return store(&s->ors, value);
    if (!rt_strcmp(name, "NR") || !rt_strcmp(name, "FNR"))
        return rt_parse_uint(terminated(s, value), *name == 'N' ? &s->nr : &s->fnr);
    if (!rt_strcmp(name, "NF") || !rt_strcmp(name, "FILENAME") || !rt_strcmp(name, "ARGC")) return -1;
    AwkVariable *v = awk_variable(s, name);
    return v ? assign(v, (AwkValue){value, 0, INPUT}) : -1;
}

int init_state(AwkState *s) {
    rt_memset(s, 0, sizeof(*s));
    s->filename = "";
    s->record.data = "";
    rt_arena_init(&s->program, 8192);
    rt_arena_init(&s->temporary, 4096);
    tool_array_init(&s->fields, sizeof(AwkText));
    tool_output_buffer_init(&s->output, 1);
    return store(&s->fs, string_text(" ")) || store(&s->ofs, string_text(" ")) ||
           store(&s->rs, string_text("\n")) || store(&s->ors, string_text("\n"));
}

void free_state(AwkState *s) {
    for (size_t i = 0; i < s->variable_count; ++i) tool_byte_buffer_free(&s->variables[i].storage);
    rt_arena_destroy(&s->program);
    rt_arena_destroy(&s->temporary);
    tool_byte_buffer_free(&s->fs);
    tool_byte_buffer_free(&s->ofs);
    tool_byte_buffer_free(&s->rs);
    tool_byte_buffer_free(&s->ors);
    tool_byte_buffer_free(&s->input);
    tool_byte_buffer_free(&s->scratch);
    tool_array_free(&s->fields);
}

/* Empty matches advance the search, not the start of the next field. */
static int next_separator(const ToolRegexPattern *pattern, AwkText line, size_t pos, size_t *start, size_t *end) {
    while (pos < line.length) {
        int result = tool_regex_search_prepared(pattern, line.data, pos, start, end);
        if (result <= 0 || *start != *end) return result;
        if (*end == line.length) break;
        pos = *end + 1U;
        while (pos < line.length && ((unsigned char)line.data[pos] & 0xc0U) == 0x80U) ++pos;
    }
    return 0;
}

static int split_fields(AwkState *s) {
    const AwkProgram *program = s->pending_fields;
    s->pending_fields = 0;
    AwkText line = s->record, fs = buffer_text(&s->fs);
    int whitespace = !fs.length || (fs.length == 1 && *fs.data == ' ');
    size_t pos = 0;
    s->nf = s->fields.count = 0;
    if (!line.length) return 0;
    for (;;) {
        size_t start = pos, end;
        int more;
        if (whitespace) {
            size_t advance = 1;
            while (pos < line.length) {
                unsigned char ch = (unsigned char)line.data[pos];
                advance = 1;
                int space = ch < 128U ? ch == ' ' || (ch >= '\t' && ch <= '\r') :
                            tool_unicode_space_at(line.data, line.length, pos, &advance);
                if (space) {
                    if (start != pos) break;
                    start += advance;
                }
                pos += advance;
            }
            if (pos == start) break;
            end = pos;
            more = pos < line.length;
            if (more) pos += advance;
        } else if (fs.length == 1U) {
            pos += rt_find_byte(line.data + pos, line.length - pos, (unsigned char)fs.data[0]);
            end = pos;
            more = pos < line.length;
            if (more) ++pos;
        } else {
            more = next_separator(&s->field_pattern, line, start, &end, &pos);
            if (more < 0) { s->error = "field separator match limit exceeded"; return -1; }
            if (!more) end = line.length;
        }
        s->last_field = (AwkText){line.data + start, end - start};
        if (s->nf < program->max_field) {
            if (s->nf == s->fields.capacity && tool_array_reserve(&s->fields, s->nf + 1U)) {
                s->error = "cannot allocate field index";
                return -1;
            }
            ((AwkText *)s->fields.data)[s->fields.count++] = s->last_field;
        }
        ++s->nf;
        if (!more || (!program->needs_nf && s->nf >= program->max_field)) break;
    }
    return 0;
}

static AwkValue number(double n) { return (AwkValue){{0,0}, n, NUMBER}; }
static AwkValue input(AwkText t) { return (AwkValue){t, 0, INPUT}; }

static AwkText number_text(double n, char digits[32]) {
    double magnitude = n < 0 ? -n : n;
    if (magnitude < 0x1p64 && (double)(unsigned long long)magnitude == magnitude) {
        if (n >= 0 && n < 10) {
            digits[0] = (char)('0' + (int)n);
            digits[1] = 0;
            return (AwkText){digits, 1};
        }
        if (n < 0) digits[0] = '-';
        size_t len = rt_unsigned_to_string((unsigned long long)magnitude, digits + (n < 0), 31U);
        return (AwkText){digits, len + (n < 0)};
    }
    return (AwkText){digits, tool_format_general(n, digits)};
}

static AwkText as_text(AwkValue v, char digits[32]) {
    if (v.kind == UNSET) return (AwkText){"", 0};
    if (v.kind != NUMBER) return v.text;
    return number_text(v.number, digits);
}

/* Arithmetic uses a numeric prefix. Comparisons and %c require the whole
   input field to be numeric, and quoted strings retain their string type. */
static int numeric(AwkState *s, AwkValue v, double *out) {
    *out = v.number;
    if (v.kind == NUMBER || v.kind == UNSET) return 1;
    const char *p = v.text.data;
    size_t n = v.text.length, used;
    while (n && tool_ascii_is_space(*p)) { ++p; --n; }
    if (tool_decimal_value(p, n, out, &used)) { s->error = "number out of range"; return 0; }
    if (!used) return 0;
    while (used < n && tool_ascii_is_space(p[used])) ++used;
    return used == n && v.kind == INPUT;
}

static double as_number(AwkState *s, AwkValue v) {
    if (v.kind == NUMBER) return v.number;
    double n;
    numeric(s, v, &n);
    return n;
}

static int truth(AwkState *s, AwkValue v) {
    if (v.kind == STRING) return v.text.length != 0;
    if (v.kind == NUMBER) return v.number != 0;
    double n;
    return numeric(s, v, &n) ? n != 0 : v.text.length != 0;
}

static int compare(AwkState *s, AwkValue a, AwkValue b) {
    double x, y;
    if (a.kind != STRING && b.kind != STRING && numeric(s, a, &x) && numeric(s, b, &y))
        return (x > y) - (x < y);
    char d1[32], d2[32];
    AwkText l = as_text(a, d1), r = as_text(b, d2);
    int cmp = memcmp(l.data, r.data, l.length < r.length ? l.length : r.length);
    return cmp ? cmp : (l.length > r.length) - (l.length < r.length);
}

static int relation(int op, int cmp) {
    return op == EQ ? cmp == 0 : op == NE ? cmp != 0 : op == LE ? cmp <= 0 :
           op == GE ? cmp >= 0 : op == '<' ? cmp < 0 : cmp > 0;
}

static AwkValue field(AwkState *s, unsigned long long n) {
    if (!n) return input(s->record);
    if (s->pending_fields && split_fields(s)) return (AwkValue){0};
    if (n > s->fields.count) return (AwkValue){0};
    return input(((AwkText *)s->fields.data)[n - 1U]);
}

static double calculate(AwkState *s, int op, double x, double y) {
    double result;
    if (op == '+') result = x + y;
    else if (op == '-') result = x - y;
    else if (op == '*') result = x * y;
    else if (!y) { s->error = "division by zero"; return 0; }
    else if (op == '/') result = x / y;
    else if (x > -0x1p63 && x < 0x1p63 && y > -0x1p63 && y < 0x1p63 &&
             (double)(long long)x == x && (double)(long long)y == y)
        return (double)((long long)x % (long long)y);
    else result = math_fmod(x, y);
    if (!math_is_finite(result)) s->error = "arithmetic overflow";
    return result;
}

static AwkValue evaluate(AwkState *s, const AwkExpression *e);

static int arithmetic_op(int op) {
    return op == '+' || op == '-' || op == '*' || op == '/' || op == '%';
}

static AwkValue operand(AwkState *s, const AwkExpression *e) {
    if (e->op == CONSTANT) return number(e->number);
    if (e->op == VARIABLE) return e->variable->value;
    if (e->op == NR) return number((double)s->nr);
    if (e->op == FNR) return number((double)s->fnr);
    if (arithmetic_op(e->op) && e->left->op == VARIABLE && e->right->op == CONSTANT &&
        e->left->variable->value.kind == NUMBER)
        return number(calculate(s, e->op, e->left->variable->value.number, e->right->number));
    return evaluate(s, e);
}

static AwkValue evaluate(AwkState *s, const AwkExpression *e) {
    int op = e->op;
    if (s->error) return number(0);
    switch (op) {
        case LITERAL: return (AwkValue){e->literal, 0, STRING};
        case CONSTANT: return number(e->number);
        case EXACT_INTEGER: return input(e->literal);
        case VARIABLE: return e->variable->value;
        case RECORD: return input(s->record);
        case FIELD: return field(s, e->field);
        case LAST_FIELD:
            if (s->pending_fields && split_fields(s)) return number(0);
            return input(s->nf ? s->last_field : s->record);
        case NR: return number((double)s->nr);
        case FNR: return number((double)s->fnr);
        case NF:
            if (s->pending_fields && split_fields(s)) return number(0);
            return number((double)s->nf);
        case ARGC: return number((double)s->argc);
        case FILENAME: return (AwkValue){string_text(s->filename), 0, STRING};
        case FS: return (AwkValue){buffer_text(&s->fs), 0, STRING};
        case OFS: return (AwkValue){buffer_text(&s->ofs), 0, STRING};
        case RS: return (AwkValue){buffer_text(&s->rs), 0, STRING};
        case ORS: return (AwkValue){buffer_text(&s->ors), 0, STRING};
        default: break;
    }
    AwkValue a = e->left ? operand(s, e->left) : input(s->record);
    char d1[32], d2[32];
    switch (op) {
        case '!': return number(!truth(s, a));
        case AND: return number(truth(s, a) && truth(s, evaluate(s, e->right)));
        case OR: return number(truth(s, a) || truth(s, evaluate(s, e->right)));
        case '?': return evaluate(s, truth(s, a) ? e->right : e->other);
        case LENGTH: {
            AwkText t = as_text(a, d1);
            return number((double)rt_utf8_codepoint_count(t.data, t.length));
        }
        case INTEGER: return number(math_trunc(as_number(s, a)));
        case NEGATE: return number(-as_number(s, a));
        case POSITIVE: return number(as_number(s, a));
        case INDIRECT: {
            double index = as_number(s, a);
            if (index < 0 || index >= 0x1p64) { s->error = "invalid field index"; return number(0); }
            return field(s, (unsigned long long)index);
        }
        case PRE_INC: case POST_INC: case PRE_DEC: case POST_DEC: {
            double before = as_number(s, a);
            double after = before + (op == PRE_INC || op == POST_INC ? 1 : -1);
            e->left->variable->value = number(after);
            return number(op == PRE_INC || op == PRE_DEC ? after : before);
        }
        case MATCH: case NOT_MATCH: {
            const char *text = terminated(s, as_text(a, d1));
            size_t start, end;
            int match = tool_regex_search_prepared(e->pattern, text, 0, &start, &end);
            if (match < 0) s->error = "regex match limit exceeded";
            return number(op == MATCH ? match : !match);
        }
        default: break;
    }
    AwkValue b = operand(s, e->right);
    if (op == '=' || (op >= ADD_ASSIGN && op <= MOD_ASSIGN)) {
        if (op != '=') b = number(calculate(s, "+-*/%"[op - ADD_ASSIGN], as_number(s, a), as_number(s, b)));
        if (!s->error) {
            int rc = e->left->op == VARIABLE ? assign(e->left->variable, b) :
                     awk_assign_variable(s, e->left->name, as_text(b, d1));
            if (rc) s->error = "assignment failed";
        }
        return b;
    }
    if (op == CONCAT) {
        AwkText l = as_text(a, d1), r = as_text(b, d2);
        if (l.length >= (size_t)-1 - r.length) { s->error = "string too long"; return number(0); }
        size_t len = l.length + r.length;
        char *text = rt_arena_alloc(&s->temporary, len + 1U);
        if (!text) { s->error = "out of memory"; return number(0); }
        memcpy(text, l.data, l.length);
        memcpy(text + l.length, r.data, r.length);
        text[len] = 0;
        return (AwkValue){{text, len}, 0, STRING};
    }
    if (op == '<' || op == '>' || (op >= EQ && op <= GE)) {
        int cmp = a.kind == NUMBER && b.kind == NUMBER ?
                  (a.number > b.number) - (a.number < b.number) : compare(s, a, b);
        return number(relation(op, cmp));
    }
    return number(calculate(s, op, as_number(s, a), as_number(s, b)));
}

static int format_argument(AwkState *s, const ToolFormat *f, AwkValue value) {
    char digits[32];
    if (value.kind == NUMBER && (f->spec == 'd' || f->spec == 'i') &&
        value.number >= -0x1p63 && value.number < 0x1p63) {
        long long n = (long long)value.number;
        return tool_format_integer(&s->output, f, n < 0 ? 0ULL - (unsigned long long)n : (unsigned long long)n, n < 0);
    }
    if (f->spec == 's') {
        AwkText t = as_text(value, digits);
        return tool_format_string(&s->output, f, t.data, t.length);
    }
    if (value.text.length >= 16U && tool_contains_char("diuxXo", f->spec)) {
        /* Integer fields must not lose their low bits through binary64. */
        AwkText t = value.text;
        size_t i = 0;
        while (i < t.length && tool_ascii_is_space(t.data[i])) ++i;
        int negative = i < t.length && t.data[i] == '-';
        if (negative || (i < t.length && t.data[i] == '+')) ++i;
        unsigned long long magnitude = 0;
        int overflow = 0;
        while (i < t.length && tool_ascii_is_digit(t.data[i])) {
            unsigned int d = (unsigned int)(t.data[i++] - '0');
            if (magnitude > (ULLONG_MAX - d) / 10U) overflow = 1;
            magnitude = magnitude * 10U + d;
        }
        if (i < t.length && t.data[i] == '.') {
            ++i;
            while (i < t.length && tool_ascii_is_digit(t.data[i])) ++i;
        }
        if (i == t.length || (t.data[i] != 'e' && t.data[i] != 'E')) {
            if (overflow || ((f->spec == 'd' || f->spec == 'i') && magnitude > (unsigned long long)LLONG_MAX + negative)) {
                s->error = "printf integer out of range";
                return -2;
            }
            return tool_format_integer(&s->output, f, magnitude, negative && magnitude);
        }
    }
    double n = 0;
    int is_number = !(f->spec == 'c' && value.kind == STRING) && numeric(s, value, &n);
    if (f->spec == 'c' && !is_number) {
        char c = value.text.length ? value.text.data[0] : 0;
        return tool_format_string(&s->output, f, &c, 1);
    }
    if (tool_contains_char("eEfFgG", f->spec)) return tool_format_float(&s->output, f, n);
    if (!tool_contains_char("cdiuxXo", f->spec)) return -2;
    if (math_abs(n) >= 0x1p64 || ((f->spec == 'd' || f->spec == 'i') && (n < -0x1p63 || n >= 0x1p63))) {
        s->error = "printf integer out of range";
        return -2;
    }
    unsigned long long magnitude = (unsigned long long)math_abs(n);
    if (f->spec == 'c') {
        char c = (char)(n < 0 ? 0ULL - magnitude : magnitude);
        return tool_format_string(&s->output, f, &c, 1);
    }
    return tool_format_integer(&s->output, f, magnitude, n < 0 && magnitude);
}

static int formatted(AwkState *s, const AwkStatement *st) {
    const AwkExpression *arg = st->expr;
    const AwkFormat *part = st->format;
    AwkFormat dynamic;
    char digits[32];
    AwkText format = part ? (AwkText){"", 0} : as_text(evaluate(s, arg), digits);
    const char *p = format.data;
    if (p[format.length]) {
        /* Regex evaluation in an argument may reuse the field scratch buffer. */
        char *copy = rt_arena_alloc(&s->temporary, format.length + 1U);
        if (!copy) { s->error = "out of memory"; return -2; }
        memcpy(copy, p, format.length);
        copy[format.length] = 0;
        p = copy;
    }
    arg = arg->next;
    for (; (part || *p) && !s->error; part = part->next) {
        if (!part) {
            if (awk_format_part(&p, &dynamic)) return -2;
            dynamic.next = 0;
            part = &dynamic;
        }
        if (part->text.length) {
            if (tool_output_buffer_write(&s->output, part->text.data, part->text.length)) return -1;
            continue;
        }
        ToolFormat f = part->field;
        for (int i = 0; i < 2; ++i) {
            int *item = i ? &f.precision : &f.width;
            if (*item != -2) continue;
            if (!arg) return -2;
            double n = as_number(s, evaluate(s, arg));
            if (math_abs(n) > 2147483647.0) return -2;
            if (n < 0 && !i) f.left = 1;
            *item = n < 0 && i ? -1 : (int)math_abs(n);
            arg = arg->next;
        }
        if (!arg) return -2;
        int rc = format_argument(s, &f, operand(s, arg));
        if (rc) return rc;
        arg = arg->next;
    }
    return 0;
}

static int print(AwkState *s, const AwkExpression *e) {
    if (!e) {
        if (tool_output_buffer_write(&s->output, s->record.data, s->record.length)) return -1;
        return tool_output_buffer_write(&s->output, (const char *)s->ors.data, s->ors.size);
    }
    for (; e; e = e->next) {
        char digits[32];
        char *dest = s->output.buffer + s->output.length;
        char *numeric_text = sizeof(s->output.buffer) - s->output.length >= sizeof(digits) ? dest : digits;
        AwkText t;
        switch (e->op) {
            case RECORD: t = s->record; break;
            case FIELD:
                if (s->pending_fields && split_fields(s)) return -1;
                t = e->field > s->fields.count ? (AwkText){"", 0} : ((AwkText *)s->fields.data)[e->field - 1U];
                break;
            case LAST_FIELD:
                if (s->pending_fields && split_fields(s)) return -1;
                t = s->nf ? s->last_field : s->record;
                break;
            case LITERAL: t = e->literal; break;
            case VARIABLE:
                if (e->variable->value.kind == NUMBER) t = number_text(e->variable->value.number, numeric_text);
                else t = as_text(e->variable->value, numeric_text);
                break;
            case NR: t = number_text((double)s->nr, numeric_text); break;
            case FNR: t = number_text((double)s->fnr, numeric_text); break;
            case NF:
                if (s->pending_fields && split_fields(s)) return -1;
                t = (AwkText){numeric_text, rt_unsigned_to_string(s->nf, numeric_text, sizeof(digits))};
                break;
            default: t = as_text(operand(s, e), numeric_text); break;
        }
        const ToolByteBuffer *sep = e->next ? &s->ofs : &s->ors;
        if (sep->size == 1 && t.length < sizeof(s->output.buffer) - s->output.length) {
            if (t.data != dest) memcpy(dest, t.data, t.length);
            s->output.length += t.length;
            s->output.buffer[s->output.length++] = (char)sep->data[0];
        } else {
            if (t.data == dest) s->output.length += t.length;
            else if (tool_output_buffer_write(&s->output, t.data, t.length)) return -1;
            if (tool_output_buffer_write(&s->output, (const char *)sep->data, sep->size)) return -1;
        }
    }
    return 0;
}

static void reset_temporary(AwkState *s) {
    if (s->temporary.blocks) rt_arena_reset(&s->temporary);
}

static int condition(AwkState *s, const AwkExpression *e) {
    /* Avoid building intermediate string/number values on every record
       or loop iteration for simple comparisons against a constant. */
    int op = e->op;
    if ((op == '<' || op == '>' || (op >= EQ && op <= GE)) && e->right->op == CONSTANT) {
        const AwkExpression *left = e->left;
        double x, y = e->right->number;
        if (left->op == NR) x = (double)s->nr;
        else if (left->op == FNR) x = (double)s->fnr;
        else if (left->op == VARIABLE && left->variable->value.kind == NUMBER) x = left->variable->value.number;
        else return truth(s, evaluate(s, e));
        return relation(op, (x > y) - (x < y));
    }
    return truth(s, evaluate(s, e));
}

/* In statement position the old value of a post-increment is unused.
   A loop body can change the variable's type, so check it on each step. */
static void update(AwkState *s, const AwkExpression *e) {
    int op = e->op;
    if (op >= PRE_INC && op <= POST_DEC) {
        AwkValue *v = &e->left->variable->value;
        if (v->kind == NUMBER) {
            v->number += op == PRE_INC || op == POST_INC ? 1 : -1;
            return;
        }
    } else if ((op == '=' || (op >= ADD_ASSIGN && op <= MOD_ASSIGN)) && e->left->op == VARIABLE) {
        AwkValue *v = &e->left->variable->value;
        const AwkExpression *rhs = e->right;
        int arithmetic;
        if (op == '=') {
            arithmetic = rhs->op;
            if (!arithmetic_op(arithmetic) || rhs->left->op != VARIABLE ||
                rhs->left->variable != e->left->variable) {
                evaluate(s, e);
                return;
            }
            rhs = rhs->right;
        } else arithmetic = "+-*/%"[op - ADD_ASSIGN];
        if (v->kind == NUMBER && (rhs->op == CONSTANT ||
            (rhs->op == VARIABLE && rhs->variable->value.kind == NUMBER))) {
            double y = rhs->op == CONSTANT ? rhs->number : rhs->variable->value.number;
            double result = calculate(s, arithmetic, v->number, y);
            if (!s->error) v->number = result;
            return;
        }
    }
    evaluate(s, e);
}

static void execute(AwkState *s, const AwkStatement *st) {
    for (; st && !s->error && !s->flow; st = st->next) {
        reset_temporary(s);
        const AwkExpression *e = st->expr;
        if (st->kind == PRINT || st->kind == PRINTF) {
            int rc = st->kind == PRINT ? print(s, e) : formatted(s, st);
            if (rc && !s->error) s->error = rc == -1 ? "write error" : "invalid printf format or missing argument";
        } else if (st->kind == EXPR) {
            update(s, e);
        } else if (st->kind == IF) {
            execute(s, condition(s, e) ? st->body : st->otherwise);
        } else if (st->kind == LOOP) {
            if (st->init) evaluate(s, st->init);
            const AwkStatement *body = st->body;
            int single = body && !body->next ? body->kind : -1;
            AwkValue *counter = 0;
            if (e && e->op == '<' && e->left->op == VARIABLE && e->right->op == CONSTANT &&
                st->step && (st->step->op == PRE_INC || st->step->op == POST_INC) &&
                st->step->left->variable == e->left->variable)
                counter = &e->left->variable->value;
            while (!s->error) {
                reset_temporary(s);
                if (counter && counter->kind == NUMBER) {
                    if (!(counter->number < e->right->number)) break;
                } else if (e && !condition(s, e)) break;
                if (s->error) break;
                if (single == PRINT) {
                    if (print(s, body->expr) && !s->error) s->error = "write error";
                } else if (single == EXPR) update(s, body->expr);
                else execute(s, body);
                if (s->flow == BREAK) { s->flow = 0; break; }
                if (s->flow == CONTINUE) s->flow = 0;
                if (s->flow || s->error) break;
                /* The body can reassign the loop variable, even in print. */
                if (counter && counter->kind == NUMBER) counter->number += 1;
                else if (st->step) update(s, st->step);
            }
        } else {
            s->flow = st->kind;
            if (st->kind == EXIT) {
                s->exiting = 1;
                if (e) {
                    double status = as_number(s, evaluate(s, e));
                    if (status < 0 || status > 255) s->error = "invalid exit status";
                    else s->status = (int)status;
                }
            }
        }
    }
}

int execute_clauses(const AwkProgram *program, AwkClauseKind kind, AwkState *s) {
    s->flow = 0;
    for (const AwkClause *c = program->clauses[kind]; c && !s->flow && !s->error; c = c->next) {
        if (c->condition) {
            reset_temporary(s);
            if (!condition(s, c->condition)) continue;
        }
        execute(s, c->body);
    }
    if (!s->error) return 0;
    tool_write_error("awk", s->error, 0);
    return -1;
}

static int emit_record(const AwkProgram *program, AwkState *s, char *text, size_t length) {
    s->record = (AwkText){text, length};
    text[length] = 0;
    if (++s->nr == 0 || ++s->fnr == 0) s->error = "record counter overflow";
    s->pending_fields = program->needs_nf || program->max_field ? program : 0;
    if (program->simple_print && !s->error) {
        reset_temporary(s);
        if (print(s, program->simple_print->expr) && !s->error) s->error = "write error";
        if (!s->error) return 0;
    }
    return execute_clauses(program, AWK_CLAUSE_MAIN, s);
}

/* No observable record state: copy complete blocks and only synthesize the
   missing final separator. Still reject binary data like the record path. */
static int copy_records(int fd, AwkState *s) {
    char data[16384];
    long n;
    char last = '\n';
    while ((n = platform_read(fd, data, sizeof(data))) > 0) {
        if (rt_find_byte(data, (size_t)n, 0) < (size_t)n) {
            tool_write_error("awk", "NUL byte in input: ", s->filename);
            return -1;
        }
        if (tool_output_buffer_write(&s->output, data, (size_t)n)) goto error;
        last = data[n - 1];
    }
    if (n < 0) { tool_write_error("awk", "read error on ", s->filename); return -1; }
    if (last == '\n' || !tool_output_buffer_write_char(&s->output, '\n')) return 0;
error:
    tool_write_error("awk", "write error", 0);
    return -1;
}

int awk_stream(int fd, const AwkProgram *program, AwkState *s) {
    ToolByteBuffer *input = &s->input;
    if (program->simple_print && !program->clauses[AWK_CLAUSE_END] &&
        !s->nr && !s->fnr && s->rs.size == 1 && *s->rs.data == '\n' && s->ors.size == 1 && *s->ors.data == '\n') {
        const AwkExpression *e = program->simple_print->expr;
        if (!e || (e->op == RECORD && !e->next)) return copy_records(fd, s);
    }
    input->size = 0;
    for (;;) {
        if (tool_byte_buffer_reserve_extra(input, 65536U + 1U)) {
            tool_write_error("awk", "cannot grow record buffer", 0);
            return -1;
        }
        char *data = (char *)input->data;
        long bytes = platform_read(fd, data + input->size, 65536U);
        if (bytes < 0) { tool_write_error("awk", "read error on ", s->filename); return -1; }
        if (!bytes) return input->size ? emit_record(program, s, data, input->size) : 0;
        size_t start = 0, end = input->size + (size_t)bytes;
        size_t valid = input->size + rt_find_byte(data + input->size, (size_t)bytes, 0);
        for (size_t i = input->size; i < end;) {
            size_t size = s->rs.size ? s->rs.size : 1U;
            char last = s->rs.size ? (char)s->rs.data[size - 1U] : '\n';
            while (i < end) {
                i += rt_find_byte(data + i, valid - i, (unsigned char)last);
                if (i == end) break;
                if (i == valid) { tool_write_error("awk", "NUL byte in input: ", s->filename); return -1; }
                ++i;
                if (i - start < size ||
                    (size > 1U && memcmp(data + i - size, s->rs.data, size - 1U))) continue;
                if (emit_record(program, s, data + start, i - start - size)) return -1;
                if (s->exiting) return 0;
                start = i;
                break;
            }
        }
        /* Only a record spanning reads needs moving. A zero-byte read
           leaves the last complete record and its field views valid for END. */
        input->size = end - start;
        if (start && input->size) memmove(data, data + start, input->size);
    }
}
