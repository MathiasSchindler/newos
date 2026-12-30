/* Record handling, expression evaluation, and statement execution. */

#include "awk_impl.h"

#include <limits.h>

static AwkText buffer_text(const ToolByteBuffer *buffer) {
    AwkText value = {buffer->data ? (const char *)buffer->data : "", buffer->size};
    return value;
}

static AwkText string_text(const char *text) {
    AwkText value = {text, rt_strlen(text)};
    return value;
}

static int store_text(ToolByteBuffer *buffer, AwkText value) {
    if (value.data == (const char *)buffer->data) return 0;
    buffer->size = 0U;
    return tool_byte_buffer_append_text(buffer, value.data, value.length);
}

static const char *terminated_text(AwkState *state, AwkText value) {
    if (value.data[value.length] == '\0') return value.data;
    if (store_text(&state->scratch, value) != 0) return 0;
    return (const char *)state->scratch.data;
}

static AwkVariable *find_variable(AwkState *state, const char *name) {
    for (size_t i = 0; i < state->variable_count; ++i) {
        if (rt_strcmp(state->variables[i].name, name) == 0) return &state->variables[i];
    }
    return 0;
}

int awk_assign_variable(AwkState *state, const char *name, AwkText value, int numeric) {
    AwkVariable *variable;
    if (rt_strcmp(name, "FS") == 0) {
        if (store_text(&state->fs, value) != 0) return -1;
        if (value.length > 1U) return tool_regex_prepare(&state->field_pattern, (const char *)state->fs.data);
        return 0;
    }
    if (rt_strcmp(name, "OFS") == 0) return store_text(&state->ofs, value);
    if (rt_strcmp(name, "RS") == 0) return store_text(&state->rs, value);
    if (rt_strcmp(name, "ORS") == 0) return store_text(&state->ors, value);
    if (rt_strcmp(name, "NR") == 0 || rt_strcmp(name, "FNR") == 0) {
        const char *text = terminated_text(state, value);
        return text ? rt_parse_uint(text, name[0] == 'N' ? &state->nr : &state->fnr) : -1;
    }
    if (rt_strcmp(name, "NF") == 0 || rt_strcmp(name, "ARGC") == 0 || rt_strcmp(name, "FILENAME") == 0) return -1;

    variable = find_variable(state, name);
    if (!variable) {
        size_t size = rt_strlen(name) + 1U;
        if (state->variable_count == AWK_MAX_VARIABLES) return -1;
        variable = &state->variables[state->variable_count];
        variable->name = rt_malloc(size);
        if (!variable->name) return -1;
        memcpy(variable->name, name, size);
        ++state->variable_count;
    }
    variable->numeric = numeric;
    return store_text(&variable->value, value);
}

int init_state(AwkState *state) {
    rt_memset(state, 0, sizeof(*state));
    state->filename = "";
    tool_array_init(&state->fields, sizeof(AwkText));
    tool_output_buffer_init(&state->output, 1);
    if (store_text(&state->fs, string_text(" ")) != 0 ||
        store_text(&state->ofs, string_text(" ")) != 0 ||
        store_text(&state->rs, string_text("\n")) != 0 ||
        store_text(&state->ors, string_text("\n")) != 0) return -1;
    return 0;
}

void free_state(AwkState *state) {
    for (size_t i = 0; i < state->variable_count; ++i) {
        rt_free(state->variables[i].name);
        tool_byte_buffer_free(&state->variables[i].value);
    }
    tool_byte_buffer_free(&state->fs);
    tool_byte_buffer_free(&state->ofs);
    tool_byte_buffer_free(&state->rs);
    tool_byte_buffer_free(&state->ors);
    tool_byte_buffer_free(&state->line);
    tool_byte_buffer_free(&state->scratch);
    tool_array_free(&state->fields);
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

static int split_fields(const AwkProgram *program, AwkState *state) {
    AwkText line = buffer_text(&state->line);
    AwkText fs = buffer_text(&state->fs);
    int whitespace = !fs.length || (fs.length == 1U && fs.data[0] == ' ');
    size_t pos = 0U;

    state->nf = state->fields.count = 0U;
    if (!line.length || (!program->needs_nf && !program->max_field)) return 0;
    for (;;) {
        size_t start = pos, end;
        int more;
        if (whitespace) {
            size_t advance = 1U;
            while (pos < line.length) {
                unsigned char ch = (unsigned char)line.data[pos];
                int space;
                advance = 1U;
                if (ch < 128U) space = ch == ' ' || (ch >= '\t' && ch <= '\r');
                else space = tool_unicode_space_at(line.data, line.length, pos, &advance);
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
            while (pos < line.length && line.data[pos] != fs.data[0]) ++pos;
            end = pos;
            more = pos < line.length;
            if (more) ++pos;
        } else {
            more = next_separator(&state->field_pattern, line, start, &end, &pos);
            if (more < 0) {
                tool_write_error("awk", "field separator match limit exceeded", 0);
                return -1;
            }
            if (!more) end = line.length;
        }

        state->last_field.data = line.data + start;
        state->last_field.length = end - start;
        if (state->nf < program->max_field) {
            if (state->nf == state->fields.capacity && tool_array_reserve(&state->fields, state->nf + 1U) != 0) {
                tool_write_error("awk", "cannot allocate field index", 0);
                return -1;
            }
            ((AwkText *)state->fields.data)[state->fields.count++] = state->last_field;
        }
        ++state->nf;
        if (!more || (!program->needs_nf && state->nf >= program->max_field)) break;
    }
    return 0;
}

static AwkText expression_text(const AwkExpression *expression, AwkState *state, char digits[32]) {
    unsigned long long number;
    switch (expression->type) {
        case AWK_EXPR_WHOLE_LINE: return buffer_text(&state->line);
        case AWK_EXPR_FIELD: {
            if (expression->number > state->fields.count) return string_text("");
            const AwkText *field = tool_array_get_const(&state->fields, (size_t)expression->number - 1U);
            return *field;
        }
        case AWK_EXPR_LAST_FIELD: return state->nf ? state->last_field : buffer_text(&state->line);
        case AWK_EXPR_FS: return buffer_text(&state->fs);
        case AWK_EXPR_OFS: return buffer_text(&state->ofs);
        case AWK_EXPR_RS: return buffer_text(&state->rs);
        case AWK_EXPR_ORS: return buffer_text(&state->ors);
        case AWK_EXPR_FILENAME: return string_text(state->filename);
        case AWK_EXPR_VARIABLE: {
            AwkVariable *variable = find_variable(state, expression->text);
            return variable ? buffer_text(&variable->value) : string_text("");
        }
        case AWK_EXPR_NUMBER:
        case AWK_EXPR_STRING: return string_text(expression->text);
        case AWK_EXPR_NR: number = state->nr; break;
        case AWK_EXPR_NF: number = state->nf; break;
        case AWK_EXPR_FNR: number = state->fnr; break;
        case AWK_EXPR_ARGC: number = state->argc; break;
        default: return string_text("");
    }
    rt_unsigned_to_string(number, digits, 32U);
    return string_text(digits);
}

static int may_be_numeric(const AwkExpression *expression, AwkState *state) {
    if (expression->type == AWK_EXPR_VARIABLE) {
        AwkVariable *variable = find_variable(state, expression->text);
        return variable && variable->numeric;
    }
    return expression->type != AWK_EXPR_STRING && expression->type != AWK_EXPR_FILENAME;
}

/* Keep the sign separate so the magnitude of LLONG_MIN is representable. */
static int integer_part(AwkText text, unsigned long long *magnitude, int *negative) {
    size_t i = 0U;
    int digits = 0;
    *magnitude = 0ULL;
    while (i < text.length && rt_is_space(text.data[i])) ++i;
    *negative = i < text.length && text.data[i] == '-';
    if (*negative || (i < text.length && text.data[i] == '+')) ++i;
    while (i < text.length && text.data[i] >= '0' && text.data[i] <= '9') {
        unsigned int digit = (unsigned int)(text.data[i++] - '0');
        if (*magnitude > (ULLONG_MAX - digit) / 10ULL) return -1;
        *magnitude = *magnitude * 10ULL + digit;
        digits = 1;
    }
    if (i < text.length && text.data[i] == '.') {
        ++i;
        while (i < text.length && text.data[i] >= '0' && text.data[i] <= '9') {
            digits = 1;
            ++i;
        }
    }
    while (i < text.length && rt_is_space(text.data[i])) ++i;
    if (!*magnitude) *negative = 0;
    return digits && i == text.length;
}

static int write_repeated_char(AwkState *state, char ch, size_t count) {
    char buffer[64];
    rt_memset(buffer, ch, sizeof(buffer));
    while (count) {
        size_t chunk = count > sizeof(buffer) ? sizeof(buffer) : count;
        if (tool_output_buffer_write(&state->output, buffer, chunk) != 0) return -1;
        count -= chunk;
    }
    return 0;
}

static int write_padded_text(AwkState *state, AwkText text, size_t width, int left_align, char pad) {
    size_t padding = width > text.length ? width - text.length : 0U;
    if (padding && !left_align && write_repeated_char(state, pad, padding) != 0) return -1;
    if (tool_output_buffer_write(&state->output, text.data, text.length) != 0) return -1;
    if (padding && left_align) return write_repeated_char(state, ' ', padding);
    return 0;
}

static int write_formatted_number(AwkState *state, unsigned long long magnitude, int negative,
                                  char specifier, size_t width, int left_align, char pad, int precision) {
    char digits[32];
    unsigned int base = specifier == 'o' ? 8U : (specifier == 'x' || specifier == 'X') ? 16U : 10U;
    size_t length, zeros, total, padding;

    tool_format_unsigned_base(magnitude, base, specifier == 'X', digits, sizeof(digits));
    length = !magnitude && precision == 0 ? 0U : rt_strlen(digits);
    zeros = precision > (int)length ? (size_t)precision - length : 0U;
    total = length + zeros + (negative ? 1U : 0U);
    padding = width > total ? width - total : 0U;
    if (pad == '0' && !left_align && precision < 0) {
        zeros += padding;
        padding = 0U;
    }
    if (padding && !left_align && write_repeated_char(state, ' ', padding) != 0) return -1;
    if (negative && tool_output_buffer_write_char(&state->output, '-') != 0) return -1;
    if (zeros && write_repeated_char(state, '0', zeros) != 0) return -1;
    if (tool_output_buffer_write(&state->output, digits, length) != 0) return -1;
    if (padding && left_align) return write_repeated_char(state, ' ', padding);
    return 0;
}

static int format_count(const char **cursor) {
    int value = 0;
    while (**cursor >= '0' && **cursor <= '9') {
        int digit = *(*cursor)++ - '0';
        if (value > (INT_MAX - digit) / 10) return -1;
        value = value * 10 + digit;
    }
    return value;
}

enum { AWK_WRITE_ERROR = -1, AWK_FORMAT_ERROR = -2, AWK_NUMBER_ERROR = -3, AWK_MEMORY_ERROR = -4 };

static int execute_printf_statement(const AwkStatement *statement, AwkState *state) {
    char format_digits[32];
    const char *p = terminated_text(state, expression_text(&statement->expressions[0], state, format_digits));
    size_t arg = 1U;
    if (!p) return AWK_MEMORY_ERROR;

    while (*p) {
        int left_align = 0, width, precision = -1;
        char pad = ' ', specifier, digits[32];
        const AwkExpression *expression;
        AwkText value;
        unsigned long long magnitude;
        int negative, numeric;

        if (*p != '%') {
            const char *start = p;
            while (*p && *p != '%') ++p;
            if (tool_output_buffer_write(&state->output, start, (size_t)(p - start)) != 0) return AWK_WRITE_ERROR;
            continue;
        }
        ++p;
        if (*p == '%') {
            if (tool_output_buffer_write_char(&state->output, *p++) != 0) return AWK_WRITE_ERROR;
            continue;
        }
        while (*p == '-' || *p == '0') {
            if (*p == '-') left_align = 1;
            else pad = '0';
            ++p;
        }
        width = format_count(&p);
        if (width < 0) return AWK_FORMAT_ERROR;
        if (*p == '.') {
            ++p;
            precision = format_count(&p);
            if (precision < 0) return AWK_FORMAT_ERROR;
        }
        if (!*p || arg >= statement->expression_count) return AWK_FORMAT_ERROR;
        specifier = *p++;
        expression = &statement->expressions[arg++];
        value = expression_text(expression, state, digits);
        if (specifier == 's') {
            if (precision >= 0 && value.length > (size_t)precision) value.length = (size_t)precision;
            if (write_padded_text(state, value, (size_t)width, left_align, pad) != 0) return AWK_WRITE_ERROR;
            continue;
        }
        if (specifier == 'c') {
            char ch = value.data[0];
            if (may_be_numeric(expression, state)) {
                numeric = integer_part(value, &magnitude, &negative);
                if (numeric < 0) return AWK_NUMBER_ERROR;
                if (numeric) ch = (char)(negative ? 0ULL - magnitude : magnitude);
            }
            AwkText character = {&ch, 1U};
            if (write_padded_text(state, character, (size_t)width, left_align, pad) != 0) return AWK_WRITE_ERROR;
            continue;
        }
        if (integer_part(value, &magnitude, &negative) < 0) return AWK_NUMBER_ERROR;
        if (specifier == 'd' || specifier == 'i') {
            if (magnitude > (unsigned long long)LLONG_MAX + (unsigned int)negative) return AWK_NUMBER_ERROR;
        } else if (specifier == 'x' || specifier == 'X' || specifier == 'o' || specifier == 'u') {
            if (negative) magnitude = 0ULL - magnitude;
            negative = 0;
        } else {
            return AWK_FORMAT_ERROR;
        }
        if (write_formatted_number(state, magnitude, negative, specifier, (size_t)width,
                                   left_align, pad, precision) != 0) return AWK_WRITE_ERROR;
    }
    return 0;
}

static int execute_statement(const AwkStatement *statement, AwkState *state) {
    char digits[32];
    if (statement->kind == AWK_STATEMENT_ASSIGN) {
        const AwkExpression *expression = &statement->expressions[0];
        AwkText value = expression_text(expression, state, digits);
        return awk_assign_variable(state, statement->variable_name, value, may_be_numeric(expression, state));
    }
    if (statement->kind == AWK_STATEMENT_PRINTF) return execute_printf_statement(statement, state);

    if (!statement->expression_count) {
        AwkText line = buffer_text(&state->line);
        if (tool_output_buffer_write(&state->output, line.data, line.length) != 0) return AWK_WRITE_ERROR;
    }
    for (size_t i = 0; i < statement->expression_count; ++i) {
        AwkText value = expression_text(&statement->expressions[i], state, digits);
        if (i && tool_output_buffer_write(&state->output, (const char *)state->ofs.data, state->ofs.size) != 0) {
            return AWK_WRITE_ERROR;
        }
        if (tool_output_buffer_write(&state->output, value.data, value.length) != 0) return AWK_WRITE_ERROR;
    }
    return tool_output_buffer_write(&state->output, (const char *)state->ors.data, state->ors.size);
}

static int compare_values(unsigned long long lhs, AwkCompareOp op, unsigned long long rhs) {
    switch (op) {
        case AWK_COMPARE_EQ: return lhs == rhs;
        case AWK_COMPARE_NE: return lhs != rhs;
        case AWK_COMPARE_LT: return lhs < rhs;
        case AWK_COMPARE_LE: return lhs <= rhs;
        case AWK_COMPARE_GT: return lhs > rhs;
        case AWK_COMPARE_GE: return lhs >= rhs;
    }
    return 0;
}

static int clause_matches(const AwkClause *clause, AwkState *state) {
    char digits[32];
    size_t start, end;
    AwkText value;
    const char *text;
    int matched;

    switch (clause->pattern_type) {
        case AWK_PATTERN_NONE: return 1;
        case AWK_PATTERN_NR: return compare_values(state->nr, clause->compare_op, clause->compare_value);
        case AWK_PATTERN_NF: return compare_values(state->nf, clause->compare_op, clause->compare_value);
        case AWK_PATTERN_FNR: return compare_values(state->fnr, clause->compare_op, clause->compare_value);
        case AWK_PATTERN_REGEX:
            value = buffer_text(&state->line);
            break;
        case AWK_PATTERN_EXPR_REGEX:
            value = expression_text(&clause->match_expression, state, digits);
            break;
    }
    text = terminated_text(state, value);
    if (!text) return AWK_MEMORY_ERROR;
    matched = tool_regex_search_prepared(&clause->pattern, text, 0U, &start, &end);
    if (matched < 0) return matched;
    return clause->pattern_type == AWK_PATTERN_EXPR_REGEX && clause->match_negated ? !matched : matched;
}

int execute_clauses(const AwkProgram *program, AwkClauseKind kind, AwkState *state) {
    for (size_t i = 0; i < program->clause_count; ++i) {
        const AwkClause *clause = &program->clauses[i];
        if (clause->kind != kind) continue;
        if (kind == AWK_CLAUSE_MAIN) {
            int matched = clause_matches(clause, state);
            if (matched < 0) {
                tool_write_error("awk", matched == AWK_MEMORY_ERROR ? "cannot copy field" : "regex match limit exceeded", 0);
                return -1;
            }
            if (!matched) continue;
        }
        for (size_t j = 0; j < clause->statement_count; ++j) {
            const AwkStatement *statement = &clause->statements[j];
            int result = execute_statement(statement, state);
            if (result == 0) continue;
            if (statement->kind == AWK_STATEMENT_ASSIGN) {
                tool_write_error("awk", "cannot assign ", statement->variable_name);
            } else if (result == AWK_FORMAT_ERROR) {
                tool_write_error("awk", "invalid printf format or missing argument", 0);
            } else if (result == AWK_NUMBER_ERROR) {
                tool_write_error("awk", "printf integer out of range", 0);
            } else if (result == AWK_MEMORY_ERROR) {
                tool_write_error("awk", "cannot copy format", 0);
            } else {
                tool_write_error("awk", "write error", 0);
            }
            return -1;
        }
    }
    return 0;
}

static int emit_record(const AwkProgram *program, AwkState *state, size_t length) {
    state->line.size = length;
    state->line.data[length] = '\0';
    if (state->nr == ULLONG_MAX || state->fnr == ULLONG_MAX) {
        tool_write_error("awk", "record counter overflow", 0);
        return -1;
    }
    ++state->nr;
    ++state->fnr;
    if (split_fields(program, state) != 0) return -1;
    return execute_clauses(program, AWK_CLAUSE_MAIN, state);
}

int awk_stream(int fd, const AwkProgram *program, AwkState *state) {
    unsigned char chunk[65536];
    size_t length = 0U;
    long bytes;

    while ((bytes = platform_read(fd, chunk, sizeof(chunk))) > 0) {
        size_t i = 0U;
        unsigned char *line;
        /* Keep the last complete record intact until new input actually arrives. */
        state->line.size = length;
        if (tool_byte_buffer_reserve_extra(&state->line, (size_t)bytes + 1U) != 0) {
            tool_write_error("awk", "cannot grow record buffer", 0);
            return -1;
        }
        line = state->line.data;
        while (i < (size_t)bytes) {
            size_t size = state->rs.size;
            unsigned char last = size ? state->rs.data[size - 1U] : '\n';
            do {
                unsigned char ch = chunk[i++];
                if (ch == '\0') {
                    tool_write_error("awk", "NUL byte in input: ", state->filename);
                    return -1;
                }
                if (ch == last && (size <= 1U ||
                    (length >= size - 1U && memcmp(line + length - (size - 1U), state->rs.data, size - 1U) == 0))) {
                    if (size > 1U) length -= size - 1U;
                    if (emit_record(program, state, length) != 0) return -1;
                    length = 0U;
                    break;
                }
                line[length++] = ch;
            } while (i < (size_t)bytes);
        }
    }
    if (bytes < 0) {
        tool_write_error("awk", "read error on ", state->filename);
        return -1;
    }
    return length ? emit_record(program, state, length) : 0;
}
