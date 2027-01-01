#include "ir_internal.h"
#include "tool_util.h"

int ir_text_equals(const char *lhs, const char *rhs);
int ir_starts_with(const char *text, const char *prefix);
const char *ir_skip_spaces(const char *text);
int ir_is_identifier_char(char ch);
static int ir_expr_has_side_effect_risk(const char *expr);
static int assignment_token(const IrOperand *value);
static void ir_format_signed_value(long long value, char *buffer, size_t buffer_size);
static int ir_copy_identifier(char *buffer, size_t buffer_size, const char *start, const char *end);
static void ir_clear_local_values(IrOptimizerState *state);
static void ir_invalidate_local_value(IrOptimizerState *state, const char *name);
static int ir_starts_block_boundary(const char *line);
static const char *ir_find_separator_outside_quotes(const char *text, const char *separator);
static const char *ir_trim_trailing_spaces(const char *start, const char *end);
static int ir_strip_outer_parens(const char *expr, char *buffer, size_t buffer_size);
static int ir_try_simplify_conditional_expr(const char *expr, char *buffer, size_t buffer_size);
static int ir_normalize_expr_text(const char *expr, char *buffer, size_t buffer_size);
static int ir_expr_is_trivial_value(const char *expr);
static int ir_expr_text_equals(const char *lhs, const char *rhs);
static int ir_assignment_is_noop(const char *name, const char *expr);
static int ir_optimize_expr(const char *expr, const IrOperand *first,
                                 const IrOptimizerState *state,
                                 char *buffer,
                                 size_t buffer_size,
                                 int *changed_out,
                                 int *constant_out,
                                 long long *value_out);
static int ir_assignment_op_is_noop(const char *op, long long value);
static int ir_rewrite_expr_line(CompilerIr *ir, size_t index, const char *prefix, const char *expr);
static int ir_rewrite_branch_line(CompilerIr *ir, size_t index, const char *expr, const char *label);
static int ir_rewrite_jump_line(CompilerIr *ir, size_t index, const char *label);
static int ir_extract_store_parts(const char *line, char *name, size_t name_size, const char **expr_out);
static int ir_extract_assignment_parts(const char *expr, char *name, size_t name_size, char *op, size_t op_size, const char **rhs_out);
static int ir_extract_const_parts(const char *line, char *name, size_t name_size, const char **expr_out);
static int ir_reserve_lines(CompilerIr *ir, size_t needed);
static char *ir_build_line(CompilerIr *ir, const char *lhs, const char *mid, const char *rhs, const char *tail);
static int ir_replace_line(CompilerIr *ir, size_t index, const char *line);
static int ir_inline_calls(CompilerIr *ir);

#define IR_INLINE_FUNCTION_CAPACITY 64
#define IR_INLINE_PARAM_CAPACITY 8
#define IR_INLINE_BODY_CAPACITY 128
#define IR_INLINE_MAPPING_CAPACITY 64
#define IR_INLINE_EXPANSION_CAPACITY 256

typedef struct {
    char name[COMPILER_IR_NAME_CAPACITY];
    char type_text[128];
} IrInlineParam;

typedef struct {
    char old_name[COMPILER_IR_NAME_CAPACITY];
    char new_name[COMPILER_IR_NAME_CAPACITY];
    const char *replacement;
} IrInlineMapping;

typedef struct {
    char name[COMPILER_IR_NAME_CAPACITY];
    IrInlineParam params[IR_INLINE_PARAM_CAPACITY];
    char result_type[32];
    size_t param_count;
    size_t body_start;
    size_t body_end;
    int expression_only;
    unsigned calls;
    unsigned cost;
    int address_used;
    char return_expr[COMPILER_IR_LINE_CAPACITY];
} IrInlineFunction;

static void set_error(CompilerIr *ir, const char *message) {
    rt_copy_string(ir->error_message, sizeof(ir->error_message), message != 0 ? message : "IR error");
}

int ir_text_equals(const char *lhs, const char *rhs) {
    size_t i = 0;

    while (lhs[i] != '\0' && rhs[i] != '\0') {
        if (lhs[i] != rhs[i]) {
            return 0;
        }
        i += 1U;
    }

    return lhs[i] == rhs[i];
}

int ir_starts_with(const char *text, const char *prefix) {
    size_t i = 0;

    while (prefix[i] != '\0') {
        if (text[i] != prefix[i]) {
            return 0;
        }
        i += 1U;
    }

    return 1;
}

int ir_is_identifier_char(char ch) {
    return (ch >= 'a' && ch <= 'z') ||
           (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') ||
           ch == '_';
}

/* Text IR has no symbol IDs. A collision or shadowed name only prevents
   a rewrite, never permits deleting an observable access. */
static unsigned int ir_name_key(const char *name) {
    unsigned int hash = 0;
    while (ir_is_identifier_char(*name)) hash = 33U * hash + (unsigned char)*name++;
    return hash & 4095U;
}

void compiler_ir_mark_volatile(CompilerIr *ir, const char *name) {
    unsigned int key = ir_name_key(name);
    ir->volatile_names[key / 64] |= 1ULL << (key % 64);
}

void compiler_ir_mark_volatile_member(CompilerIr *ir, const char *name) {
    unsigned int key = ir_name_key(name);
    ir->volatile_members[key / 64] |= 1ULL << (key % 64);
}

/* A standalone declaration cannot refer to a same-named member. */
int compiler_ir_volatile_object(const CompilerIr *ir, const char *name) {
    unsigned int key = ir_name_key(name);
    return (ir->volatile_names[key / 64] & (1ULL << (key % 64))) != 0;
}

int compiler_ir_mentions_volatile(const CompilerIr *ir, const char *text) {
    while (*text) {
        if (!ir_is_identifier_char(*text)) {
            ++text;
            continue;
        }
        unsigned int key = ir_name_key(text);
        if ((ir->volatile_names[key / 64] | ir->volatile_members[key / 64]) & (1ULL << (key % 64))) return 1;
        while (ir_is_identifier_char(*text)) ++text;
    }
    return 0;
}

const char *ir_skip_spaces(const char *text) {
    while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r') {
        text += 1;
    }
    return text;
}

static int ir_expr_has_side_effect_risk(const char *expr) {
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    while (expr[i] != '\0') {
        if ((in_string || in_char) && expr[i] == '\\' && expr[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && expr[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && expr[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (in_string || in_char) {
            i += 1U;
            continue;
        }

        if ((expr[i] == '+' && expr[i + 1U] == '+') ||
            (expr[i] == '-' && expr[i + 1U] == '-') ||
            (expr[i] == '=' && expr[i + 1U] != '=' &&
             (!i || (expr[i-1] != '=' && expr[i-1] != '!' && expr[i-1] != '<' && expr[i-1] != '>') ||
              (i >= 2 && (expr[i-1] == '<' || expr[i-1] == '>') && expr[i-2] == expr[i-1])))) {
            return 1;
        }
        if (expr[i] == '&' && expr[i + 1U] != '&' && expr[i + 1U] != '=') {
            return 1;
        }
        if (expr[i] == '(') {
            size_t k = i;
            while (k > 0U && (expr[k - 1U] == ' ' || expr[k - 1U] == '\t')) {
                k -= 1U;
            }
            if (k > 0U &&
                (ir_is_identifier_char(expr[k - 1U]) || expr[k - 1U] == ')' || expr[k - 1U] == ']' ||
                 expr[k - 1U] == '*')) {
                return 1;
            }
        }
        i += 1U;
    }

    return 0;
}

static int append_text(char *buffer, size_t buffer_size, size_t *offset, const char *text) {
    size_t i = 0;

    while (text[i] != '\0') {
        if (*offset + 1 >= buffer_size) {
            return -1;
        }
        buffer[*offset] = text[i];
        *offset += 1U;
        i += 1U;
    }

    buffer[*offset] = '\0';
    return 0;
}

static int append_uint(char *buffer, size_t buffer_size, size_t *offset, unsigned long long value) {
    char scratch[32];
    rt_unsigned_to_string(value, scratch, sizeof(scratch));
    return append_text(buffer, buffer_size, offset, scratch);
}

static int ir_reserve_lines(CompilerIr *ir, size_t needed) {
    size_t new_capacity;
    char **new_lines;

    if (needed <= ir->capacity) {
        return 0;
    }
    new_capacity = ir->capacity > 0U ? ir->capacity : COMPILER_IR_INITIAL_LINE_CAPACITY;
    while (new_capacity < needed) {
        if (new_capacity > ((size_t)-1) / 2U) {
            set_error(ir, "IR instruction capacity exceeded");
            return -1;
        }
        new_capacity *= 2U;
    }
    new_lines = (char **)rt_realloc_array(ir->lines, new_capacity, sizeof(ir->lines[0]));
    if (new_lines == 0) {
        set_error(ir, "out of memory while growing IR line table");
        return -1;
    }
    ir->lines = new_lines;
    ir->capacity = new_capacity;
    return 0;
}

static char *ir_build_line(CompilerIr *ir, const char *lhs, const char *mid, const char *rhs, const char *tail) {
    size_t length = 0;
    size_t offset = 0;
    char *line;

    if (lhs != 0) length += rt_strlen(lhs);
    if (mid != 0) length += rt_strlen(mid);
    if (rhs != 0) length += rt_strlen(rhs);
    if (tail != 0) length += rt_strlen(tail);
    if (length == (size_t)-1) {
        set_error(ir, "IR instruction text exceeded addressable size");
        return 0;
    }
    line = rt_arena_alloc(&ir->storage, length + 1U);
    if (line == 0) {
        set_error(ir, "out of memory while storing IR instruction");
        return 0;
    }
    line[0] = '\0';
    if ((lhs != 0 && append_text(line, length + 1U, &offset, lhs) != 0) ||
        (mid != 0 && append_text(line, length + 1U, &offset, mid) != 0) ||
        (rhs != 0 && append_text(line, length + 1U, &offset, rhs) != 0) ||
        (tail != 0 && append_text(line, length + 1U, &offset, tail) != 0)) {
        set_error(ir, "IR instruction text exceeded line capacity");
        return 0;
    }
    return line;
}

static int ir_replace_line(CompilerIr *ir, size_t index, const char *line) {
    char *copy;

    if (index >= ir->count) {
        set_error(ir, "IR rewrite index out of range");
        return -1;
    }
    if (ir->lines[index] && ir_text_equals(ir->lines[index], line)) return 0;
    copy = ir_build_line(ir, line, 0, 0, 0);
    if (copy == 0) {
        return -1;
    }
    ir->lines[index] = copy;
    return 0;
}

static int ir_replace_line_with_lines(CompilerIr *ir, size_t index, char (*lines)[COMPILER_IR_LINE_CAPACITY], size_t line_count) {
    size_t old_count;
    size_t tail_count;
    size_t i;
    char **copies;

    if (index >= ir->count || lines == 0 || line_count == 0U) {
        set_error(ir, "IR inline replacement index out of range");
        return -1;
    }

    copies = (char **)rt_malloc(line_count * sizeof(copies[0]));
    if (copies == 0) {
        set_error(ir, "out of memory while expanding inline call");
        return -1;
    }
    for (i = 0; i < line_count; ++i) {
        copies[i] = ir_build_line(ir, lines[i], 0, 0, 0);
        if (copies[i] == 0) {
            rt_free(copies);
            return -1;
        }
    }

    old_count = ir->count;
    tail_count = old_count - index - 1U;
    if (ir_reserve_lines(ir, old_count + line_count - 1U) != 0) {
        rt_free(copies);
        return -1;
    }
    if (line_count > 1U && tail_count > 0U) {
        for (i = tail_count; i > 0U; --i) {
            ir->lines[index + line_count - 1U + i] = ir->lines[index + i];
        }
    }
    for (i = 0; i < line_count; ++i) {
        ir->lines[index + i] = copies[i];
    }
    ir->count = old_count + line_count - 1U;
    rt_free(copies);
    return 0;
}

static int ir_copy_last_identifier(const char *line, char *name, size_t name_size, const char **name_start_out) {
    const char *end;
    const char *start;

    if (line == 0) {
        return -1;
    }
    end = line + rt_strlen(line);
    while (end > line && (end[-1] == ' ' || end[-1] == '\t')) {
        end -= 1;
    }
    start = end;
    while (start > line && ir_is_identifier_char(start[-1])) {
        start -= 1;
    }
    if (start == end) {
        return -1;
    }
    if (name_start_out != 0) {
        *name_start_out = start;
    }
    return ir_copy_identifier(name, name_size, start, end);
}

static int ir_copy_text_range(char *buffer, size_t buffer_size, const char *start, const char *end) {
    size_t length = 0;

    if (buffer_size == 0 || start == 0 || end == 0 || end < start) {
        return -1;
    }
    while (start < end && length + 1U < buffer_size) {
        buffer[length++] = *start++;
    }
    buffer[length] = '\0';
    return start == end ? 0 : -1;
}

static int ir_parse_decl_type_and_name(const char *line, const char *prefix, char *type_text, size_t type_size, char *name, size_t name_size) {
    const char *cursor;
    const char *name_start = 0;
    const char *type_end;

    if (!ir_starts_with(line, prefix) ||
        ir_copy_last_identifier(line, name, name_size, &name_start) != 0) {
        return -1;
    }
    cursor = line + rt_strlen(prefix);
    type_end = name_start;
    while (type_end > cursor && (type_end[-1] == ' ' || type_end[-1] == '\t')) {
        type_end -= 1;
    }
    return ir_copy_text_range(type_text, type_size, cursor, type_end);
}

static int ir_mapping_index(const IrInlineMapping *mappings, size_t mapping_count, const char *name) {
    size_t i;

    for (i = 0; i < mapping_count; ++i) {
        if (ir_text_equals(mappings[i].old_name, name)) {
            return (int)i;
        }
    }
    return -1;
}

static int ir_add_inline_mapping(IrInlineMapping *mappings,
                                 size_t *mapping_count,
                                 const char *old_name,
                                 const char *prefix,
                                 const char *suffix) {
    size_t offset = 0;

    if (old_name == 0 || old_name[0] == '\0' || ir_mapping_index(mappings, *mapping_count, old_name) >= 0) {
        return 0;
    }
    if (*mapping_count >= IR_INLINE_MAPPING_CAPACITY) {
        return -1;
    }
    rt_copy_string(mappings[*mapping_count].old_name, sizeof(mappings[*mapping_count].old_name), old_name);
    mappings[*mapping_count].new_name[0] = '\0';
    mappings[*mapping_count].replacement = 0;
    if (append_text(mappings[*mapping_count].new_name, sizeof(mappings[*mapping_count].new_name), &offset, prefix) != 0 ||
        append_text(mappings[*mapping_count].new_name, sizeof(mappings[*mapping_count].new_name), &offset, suffix) != 0) {
        return -1;
    }
    *mapping_count += 1U;
    return 0;
}

static int ir_rewrite_identifiers(const char *text,
                                  const IrInlineMapping *mappings,
                                  size_t mapping_count,
                                  char *buffer,
                                  size_t buffer_size) {
    size_t out = 0;
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    if (buffer_size == 0) {
        return -1;
    }
    buffer[0] = '\0';
    while (text[i] != '\0') {
        char ch = text[i];

        if ((in_string || in_char) && ch == '\\' && text[i + 1U] != '\0') {
            if (out + 2U >= buffer_size) {
                return -1;
            }
            buffer[out++] = text[i++];
            buffer[out++] = text[i++];
            buffer[out] = '\0';
            continue;
        }
        if (!in_char && ch == '"') {
            in_string = !in_string;
        } else if (!in_string && ch == '\'') {
            in_char = !in_char;
        }
        if (!in_string && !in_char && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_')) {
            char name[COMPILER_IR_NAME_CAPACITY];
            size_t start = i;
            size_t length = 0;
            int mapping;
            size_t previous = start;

            while (ir_is_identifier_char(text[i])) {
                if (length + 1U < sizeof(name)) {
                    name[length++] = text[i];
                }
                i += 1U;
            }
            name[length] = '\0';
            while (previous > 0U && (text[previous - 1U] == ' ' || text[previous - 1U] == '\t')) {
                previous -= 1U;
            }
            if ((previous > 0U && text[previous - 1U] == '.') ||
                (previous > 1U && text[previous - 1U] == '>' && text[previous - 2U] == '-')) {
                mapping = -1;
            } else {
                mapping = ir_mapping_index(mappings, mapping_count, name);
            }
            if (mapping >= 0) {
                if (mappings[mapping].replacement != 0) {
                    if (append_text(buffer, buffer_size, &out, "((") != 0 ||
                        append_text(buffer, buffer_size, &out, mappings[mapping].new_name) != 0 ||
                        append_text(buffer, buffer_size, &out, ")(") != 0 ||
                        append_text(buffer, buffer_size, &out, mappings[mapping].replacement) != 0 ||
                        append_text(buffer, buffer_size, &out, "))") != 0) {
                        return -1;
                    }
                } else if (append_text(buffer, buffer_size, &out, mappings[mapping].new_name) != 0) {
                    return -1;
                }
            } else {
                while (start < i) {
                    if (out + 1U >= buffer_size) {
                        return -1;
                    }
                    buffer[out++] = text[start++];
                }
                buffer[out] = '\0';
            }
            continue;
        }
        if (out + 1U >= buffer_size) {
            return -1;
        }
        buffer[out++] = ch;
        buffer[out] = '\0';
        i += 1U;
    }
    return 0;
}

static int ir_rewrite_inline_body_line(const char *line,
                                       const IrInlineMapping *mappings,
                                       size_t mapping_count,
                                       char *buffer,
                                       size_t buffer_size) {
    const char *operand = line;
    size_t prefix_size;
    size_t i;

    if (ir_starts_with(line, "brfalse ")) {
        const char *expr_start = line + 8;
        const char *arrow = ir_find_separator_outside_quotes(expr_start, " -> ");
        char expr[COMPILER_IR_LINE_CAPACITY];
        char rewritten_expr[COMPILER_IR_LINE_CAPACITY];
        char label[COMPILER_IR_NAME_CAPACITY];
        const char *rewritten_label = label;
        size_t offset = 0;
        int mapping;

        if (arrow == 0 ||
            ir_copy_text_range(expr, sizeof(expr), expr_start, arrow) != 0 ||
            ir_copy_identifier(label, sizeof(label), arrow + 4, arrow + 4 + rt_strlen(arrow + 4)) != 0 ||
            ir_rewrite_identifiers(expr, mappings, mapping_count, rewritten_expr, sizeof(rewritten_expr)) != 0) {
            return -1;
        }
        mapping = ir_mapping_index(mappings, mapping_count, label);
        if (mapping >= 0) {
            rewritten_label = mappings[mapping].new_name;
        }
        buffer[0] = '\0';
        return append_text(buffer, buffer_size, &offset, "brfalse ") == 0 &&
                       append_text(buffer, buffer_size, &offset, rewritten_expr) == 0 &&
                       append_text(buffer, buffer_size, &offset, " -> ") == 0 &&
                       append_text(buffer, buffer_size, &offset, rewritten_label) == 0
                   ? 0
                   : -1;
    }

    if (ir_starts_with(line, "decl local obj ")) {
        char type_text[128];
        char name[COMPILER_IR_NAME_CAPACITY];
        const char *rewritten_name = name;
        size_t offset = 0;
        int mapping;

        if (ir_parse_decl_type_and_name(line, "decl local obj ", type_text, sizeof(type_text), name, sizeof(name)) != 0) {
            return -1;
        }
        mapping = ir_mapping_index(mappings, mapping_count, name);
        if (mapping >= 0) {
            rewritten_name = mappings[mapping].new_name;
        }
        buffer[0] = '\0';
        return append_text(buffer, buffer_size, &offset, "decl local obj ") == 0 &&
                       append_text(buffer, buffer_size, &offset, type_text) == 0 &&
                       append_text(buffer, buffer_size, &offset, " ") == 0 &&
                       append_text(buffer, buffer_size, &offset, rewritten_name) == 0
                   ? 0
                   : -1;
    }

    while (*operand != '\0' && *operand != ' ') {
        operand += 1;
    }
    if (*operand == '\0') {
        rt_copy_string(buffer, buffer_size, line);
        return 0;
    }
    operand += 1;
    prefix_size = (size_t)(operand - line);
    if (prefix_size >= buffer_size) {
        return -1;
    }
    for (i = 0; i < prefix_size; ++i) {
        buffer[i] = line[i];
    }
    return ir_rewrite_identifiers(operand, mappings, mapping_count, buffer + prefix_size, buffer_size - prefix_size);
}

static int ir_parse_function_name(const char *line, char *name, size_t name_size) {
    const char *start = line + 5;
    const char *end = start;

    if (!ir_starts_with(line, "func ")) {
        return -1;
    }
    while (ir_is_identifier_char(*end)) {
        end += 1;
    }
    return ir_copy_identifier(name, name_size, start, end);
}

static int ir_line_declares_static_function(const char *line, const char *name) {
    char decl_name[COMPILER_IR_NAME_CAPACITY];

    return ir_starts_with(line, "decl static func ") &&
           ir_copy_last_identifier(line, decl_name, sizeof(decl_name), 0) == 0 &&
           ir_text_equals(decl_name, name);
}

static void ir_count_inline_uses(const char *text, IrInlineFunction *functions,
                                 const unsigned *slots, unsigned char *edges) {
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    while (text[i] != '\0') {
        char ch = text[i];

        if ((in_string || in_char) && ch == '\\' && text[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && ch == '"') {
            in_string = !in_string;
        } else if (!in_string && ch == '\'') {
            in_char = !in_char;
        } else if (!in_string && !in_char &&
                   ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_')) {
            size_t start = i;
            size_t name_length;

            while (ir_is_identifier_char(text[i])) {
                i += 1U;
            }
            name_length = i - start;
            while (text[i] == ' ' || text[i] == '\t') {
                i += 1U;
            }
            unsigned mask = 2 * IR_INLINE_FUNCTION_CAPACITY - 1;
            unsigned bucket = ir_name_key(text + start) & mask;
            while (slots[bucket]) {
                unsigned target = slots[bucket] - 1;
                IrInlineFunction *fn = &functions[target];
                if (rt_strlen(fn->name) == name_length && !rt_strncmp(text + start, fn->name, name_length)) {
                    if (text[i] == '(') {
                        ++fn->calls;
                        if (edges) edges[target] = 1;
                    } else fn->address_used = 1;
                    break;
                }
                bucket = (bucket + 1) & mask;
            }
            continue;
        }
        i += 1U;
    }
}

/* Approximate instruction growth, crediting the removed body only if
   there is no non-call use. A folded constant never duplicates the body. */
static int ir_inline_fits(const IrInlineFunction *fn) {
    unsigned call = 2 + 2 * (unsigned)fn->param_count;
    if (fn->cost <= call) return 1;
    unsigned saved = fn->address_used ? 0 : fn->cost + 1;
    return fn->calls <= saved / (fn->cost - call);
}

static void ir_filter_recursive_inline_functions(const CompilerIr *ir,
                                                 IrInlineFunction *functions,
                                                 size_t *function_count) {
    unsigned char reaches[IR_INLINE_FUNCTION_CAPACITY][IR_INLINE_FUNCTION_CAPACITY];
    size_t source;
    size_t target;
    size_t through;
    size_t kept = 0;

    if (!*function_count) return;
    unsigned slots[2 * IR_INLINE_FUNCTION_CAPACITY] = {0};
    unsigned mask = 2 * IR_INLINE_FUNCTION_CAPACITY - 1;
    rt_memset(reaches, 0, sizeof(reaches));
    for (target = 0; target < *function_count; ++target) {
        unsigned bucket = ir_name_key(functions[target].name) & mask;
        while (slots[bucket]) bucket = (bucket + 1) & mask;
        slots[bucket] = (unsigned)target + 1;
    }
    source = 0;
    for (size_t line = 0; line < ir->count; ++line) {
        const char *text = ir->lines[line];
        if (!ir_starts_with(text, "store ") && !ir_starts_with(text, "eval ") &&
            !ir_starts_with(text, "ret ") && !ir_starts_with(text, "brfalse ") &&
            !ir_starts_with(text, "switch ") && !ir_starts_with(text, "initg ")) continue;
        while (source < *function_count && line >= functions[source].body_end) ++source;
        unsigned char *edges = source < *function_count && line >= functions[source].body_start ? reaches[source] : 0;
        ir_count_inline_uses(text, functions, slots, edges);
    }
    for (through = 0; through < *function_count; ++through) {
        for (source = 0; source < *function_count; ++source) {
            if (!reaches[source][through]) {
                continue;
            }
            for (target = 0; target < *function_count; ++target) {
                if (reaches[through][target]) {
                    reaches[source][target] = 1U;
                }
            }
        }
    }
    for (source = 0; source < *function_count; ++source) {
        if (!reaches[source][source] && functions[source].calls &&
            (functions[source].expression_only || ir_inline_fits(&functions[source]))) {
            if (kept != source) {
                functions[kept] = functions[source];
            }
            kept += 1U;
        }
    }
    *function_count = kept;
}

static int ir_collect_inline_functions(const CompilerIr *ir, IrInlineFunction *functions, size_t *function_count) {
    size_t i;

    *function_count = 0;
    for (i = 0; i < ir->count; ++i) {
        char name[COMPILER_IR_NAME_CAPACITY];
        size_t cursor;
        size_t body_start = 0;
        size_t end = 0;
        IrInlineFunction candidate;
        size_t body_lines;

        if (!ir_starts_with(ir->lines[i], "func ") ||
            ir_parse_function_name(ir->lines[i], name, sizeof(name)) != 0 ||
            i == 0U ||
            !ir_line_declares_static_function(ir->lines[i - 1U], name)) {
            continue;
        }
        for (end = i + 1U; end < ir->count; ++end) {
            if (ir_starts_with(ir->lines[end], "endfunc ")) {
                break;
            }
        }
        if (end >= ir->count) {
            return -1;
        }

        rt_memset(&candidate, 0, sizeof(candidate));
        rt_copy_string(candidate.name, sizeof(candidate.name), name);
        const char *result = ir_find_separator_outside_quotes(ir->lines[i], " : ");
        if (!result) continue;
        rt_copy_string(candidate.result_type, sizeof(candidate.result_type), result + 3);
        cursor = i + 1U;
        while (cursor < end && ir_starts_with(ir->lines[cursor], "decl param obj ")) {
            IrInlineParam *param;
            if (candidate.param_count >= IR_INLINE_PARAM_CAPACITY) {
                break;
            }
            param = &candidate.params[candidate.param_count];
            if (ir_parse_decl_type_and_name(ir->lines[cursor],
                                            "decl param obj ",
                                            param->type_text,
                                            sizeof(param->type_text),
                                            param->name,
                                            sizeof(param->name)) != 0) {
                break;
            }
            candidate.param_count += 1U;
            cursor += 1U;
        }
        if (cursor < end && ir_starts_with(ir->lines[cursor], "decl param obj ")) continue;
        if (cursor < end && ir_starts_with(ir->lines[cursor], "scope-enter")) {
            body_start = cursor + 1U;
        } else {
            body_start = cursor;
        }
        body_lines = end - body_start;
        if (body_lines == 0U || body_lines > IR_INLINE_BODY_CAPACITY) {
            continue;
        }
        for (cursor = i + 1; cursor < end; ++cursor) {
            if (compiler_ir_mentions_volatile(ir, ir->lines[cursor])) break;
        }
        if (cursor < end) continue;
        candidate.body_start = body_start;
        candidate.body_end = end;
        if (candidate.body_end > candidate.body_start &&
            ir_starts_with(ir->lines[candidate.body_end - 1U], "scope-exit")) {
            candidate.body_end -= 1U;
        }
        body_lines = candidate.body_end - candidate.body_start;
        /* Avoid duplicating large control-flow regions at every store site. */
        if (body_lines + 2 * candidate.param_count > 32) continue;
        candidate.cost = (unsigned)(2 * body_lines + 2 * candidate.param_count);
        for (cursor = body_start; cursor < candidate.body_end; ++cursor) {
            const char *line = ir->lines[cursor];
            if (ir_starts_with(line, "brfalse ") || ir_starts_with(line, "switch ")) candidate.cost += 3;
            if (ir_find_separator_outside_quotes(line, "{")) candidate.cost += 8;
        }
        if (body_lines == 1U && ir_starts_with(ir->lines[body_start], "ret ") &&
            !ir_expr_has_side_effect_risk(ir->lines[body_start] + 4)) {
            IrConstParser scan;
            scan.operand = 0;
            scan.state = 0;
            scan.cursor = ir->lines[body_start] + 4;
            int cost = 0;
            for (ir_const_next(&scan); scan.current.kind != IR_CONST_TOKEN_EOF; ir_const_next(&scan)) {
                if (++cost > 20 || scan.current.kind == IR_CONST_TOKEN_INVALID) break;
                if (scan.current.kind == IR_CONST_TOKEN_PUNCT) {
                    char ch = scan.current.text[0];
                    if (ch == '[' || ch == ']' || ch == '.' || ch == '?' || ch == ':') break;
                    if (ch != '(' && ch != ')') candidate.cost += ch == '/' || ch == '%' ? 4 : 1;
                }
                if (scan.current.kind == IR_CONST_TOKEN_NUMBER &&
                    (unsigned long long)scan.current.integer.value > 65535ULL) candidate.cost += 2;
                if (scan.current.kind == IR_CONST_TOKEN_IDENTIFIER) {
                    size_t arg = 0;
                    while (arg < candidate.param_count && !ir_text_equals(candidate.params[arg].name, scan.current.text)) ++arg;
                    if (arg == candidate.param_count) break;
                }
            }
            if (scan.current.kind != IR_CONST_TOKEN_EOF) continue;
            candidate.expression_only = 1;
            rt_copy_string(candidate.return_expr, sizeof(candidate.return_expr), ir->lines[body_start] + 4);
        }
        if (*function_count < IR_INLINE_FUNCTION_CAPACITY) {
            functions[*function_count] = candidate;
            *function_count += 1U;
        }
        i = end;
    }
    ir_filter_recursive_inline_functions(ir, functions, function_count);
    return 0;
}

static const IrInlineFunction *ir_find_inline_function(const IrInlineFunction *functions, size_t function_count, const char *name) {
    size_t i;

    for (i = 0; i < function_count; ++i) {
        if (ir_text_equals(functions[i].name, name)) {
            return &functions[i];
        }
    }
    return 0;
}

static int ir_copy_trimmed_arg(char *buffer, size_t buffer_size, const char *start, const char *end) {
    while (start < end && (*start == ' ' || *start == '\t')) {
        start += 1;
    }
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
        end -= 1;
    }
    return ir_copy_text_range(buffer, buffer_size, start, end);
}

static int ir_split_arguments(const char *start,
                              const char *end,
                              char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY],
                              size_t *arg_count_out) {
    const char *segment = start;
    const char *cursor = start;
    int depth = 0;
    int in_string = 0;
    int in_char = 0;
    size_t count = 0;

    while (cursor < end) {
        char ch = *cursor;
        if ((in_string || in_char) && ch == '\\' && cursor + 1 < end) {
            cursor += 2;
            continue;
        }
        if (!in_char && ch == '"') {
            in_string = !in_string;
        } else if (!in_string && ch == '\'') {
            in_char = !in_char;
        } else if (!in_string && !in_char) {
            if (ch == '(' || ch == '[') {
                depth += 1;
            } else if ((ch == ')' || ch == ']') && depth > 0) {
                depth -= 1;
            } else if (ch == ',' && depth == 0) {
                if (count >= IR_INLINE_PARAM_CAPACITY ||
                    ir_copy_trimmed_arg(args[count], COMPILER_IR_LINE_CAPACITY, segment, cursor) != 0) {
                    return -1;
                }
                count += 1U;
                segment = cursor + 1;
            }
        }
        cursor += 1;
    }
    if (segment < end || count > 0U) {
        if (count >= IR_INLINE_PARAM_CAPACITY ||
            ir_copy_trimmed_arg(args[count], COMPILER_IR_LINE_CAPACITY, segment, end) != 0) {
            return -1;
        }
        count += 1U;
    }
    *arg_count_out = count;
    return 0;
}

static int ir_find_matching_paren(const char *open, const char **close_out) {
    const char *cursor = open;
    int depth = 0;
    int in_string = 0;
    int in_char = 0;

    while (*cursor != '\0') {
        char ch = *cursor;
        if ((in_string || in_char) && ch == '\\' && cursor[1] != '\0') {
            cursor += 2;
            continue;
        }
        if (!in_char && ch == '"') {
            in_string = !in_string;
        } else if (!in_string && ch == '\'') {
            in_char = !in_char;
        } else if (!in_string && !in_char) {
            if (ch == '(') {
                depth += 1;
            } else if (ch == ')') {
                depth -= 1;
                if (depth == 0) {
                    *close_out = cursor;
                    return 0;
                }
            }
        }
        cursor += 1;
    }
    return -1;
}

static int inline_integer_type(const char *text, IrIntegerType *type) {
    if (ir_text_equals(text, "int")) *type = IR_INT;
    else if (ir_text_equals(text, "unsigned int")) *type = IR_UINT;
    else if (ir_text_equals(text, "long")) *type = IR_LONG;
    else if (ir_text_equals(text, "unsigned long")) *type = IR_ULONG;
    else return -1;
    return 0;
}

static void ir_format_integer(IrInteger integer, char *buffer, size_t size) {
    if (integer.type == IR_UINT || integer.type == IR_ULONG) {
        rt_unsigned_to_string((unsigned long long)integer.value, buffer, size);
        rt_copy_string(buffer + rt_strlen(buffer), size - rt_strlen(buffer), integer.type == IR_UINT ? "U" : "UL");
    } else {
        ir_format_signed_value(integer.value, buffer, size);
        if (integer.type == IR_LONG) rt_copy_string(buffer + rt_strlen(buffer), size - rt_strlen(buffer), "L");
    }
}

static int ir_build_inline_expression(const IrInlineFunction *function,
                                      char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY],
                                      char *buffer,
                                      size_t buffer_size) {
    IrInlineMapping mappings[IR_INLINE_MAPPING_CAPACITY];
    size_t mapping_count = 0;
    size_t i;
    size_t out = 0;
    char rewritten[COMPILER_IR_LINE_CAPACITY];
    IrTrackedValue params[IR_INLINE_PARAM_CAPACITY];
    IrOptimizerState constants = {0};
    IrIntegerType result_type;
    constants.local_values = params;

    if (!function->expression_only || function->param_count >= IR_INLINE_MAPPING_CAPACITY ||
        inline_integer_type(function->result_type, &result_type)) {
        return -1;
    }
    for (i = 0; i < function->param_count; ++i) {
        IrIntegerType type;
        IrInteger arg;
        if (inline_integer_type(function->params[i].type_text, &type)) return -1;
        if (ir_evaluate_integer(args[i], 0, &arg) == 0) {
            rt_copy_string(params[i].name, sizeof(params[i].name), function->params[i].name);
            params[i].integer = ir_integer_cast(arg, type);
            ++constants.local_value_count;
        } else if (!ir_expr_is_trivial_value(args[i])) return -1;
        rt_copy_string(mappings[mapping_count].old_name, sizeof(mappings[mapping_count].old_name), function->params[i].name);
        rt_copy_string(mappings[mapping_count].new_name, sizeof(mappings[mapping_count].new_name), function->params[i].type_text);
        mappings[mapping_count].replacement = args[i];
        mapping_count += 1U;
    }
    if (constants.local_value_count == function->param_count) {
        IrInteger result;
        char literal[32];
        if (ir_evaluate_integer(function->return_expr, &constants, &result)) return -1;
        ir_format_integer(ir_integer_cast(result, result_type), literal, sizeof(literal));
        return append_text(buffer, buffer_size, &out, "(") ||
               append_text(buffer, buffer_size, &out, literal) ||
               append_text(buffer, buffer_size, &out, ")") ? -1 : 0;
    }
    if (!ir_inline_fits(function)) return -1;
    if (ir_rewrite_identifiers(function->return_expr, mappings, mapping_count, rewritten, sizeof(rewritten)) != 0) {
        return -1;
    }
    buffer[0] = '\0';
    return append_text(buffer, buffer_size, &out, "((") == 0 &&
                   append_text(buffer, buffer_size, &out, function->result_type) == 0 &&
                   append_text(buffer, buffer_size, &out, ")(") == 0 &&
                   append_text(buffer, buffer_size, &out, rewritten) == 0 &&
                   append_text(buffer, buffer_size, &out, "))") == 0
               ? 0
               : -1;
}

static int ir_rewrite_inline_expr_calls(const char *expr,
                                        const IrInlineFunction *functions,
                                        size_t function_count,
                                        char *buffer,
                                        size_t buffer_size,
                                        int *changed_out) {
    size_t out = 0;
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    buffer[0] = '\0';
    *changed_out = 0;
    while (expr[i] != '\0') {
        char ch = expr[i];

        if ((in_string || in_char) && ch == '\\' && expr[i + 1U] != '\0') {
            if (out + 2U >= buffer_size) return -1;
            buffer[out++] = expr[i++];
            buffer[out++] = expr[i++];
            buffer[out] = '\0';
            continue;
        }
        if (!in_char && ch == '"') {
            in_string = !in_string;
        } else if (!in_string && ch == '\'') {
            in_char = !in_char;
        }
        if (!in_string && !in_char && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_')) {
            char name[COMPILER_IR_NAME_CAPACITY];
            size_t start = i;
            size_t length = 0;
            const char *after_name;
            const char *open;
            const char *close = 0;
            const IrInlineFunction *function;

            while (ir_is_identifier_char(expr[i])) {
                if (length + 1U < sizeof(name)) {
                    name[length++] = expr[i];
                }
                i += 1U;
            }
            name[length] = '\0';
            after_name = ir_skip_spaces(expr + i);
            open = after_name;
            function = ir_find_inline_function(functions, function_count, name);
            if (function != 0 && function->expression_only && *open == '(' && ir_find_matching_paren(open, &close) == 0) {
                char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY];
                size_t arg_count = 0;
                char replacement[COMPILER_IR_LINE_CAPACITY];
                if (ir_split_arguments(open + 1, close, args, &arg_count) == 0 &&
                    arg_count == function->param_count &&
                    ir_build_inline_expression(function, args, replacement, sizeof(replacement)) == 0 &&
                    append_text(buffer, buffer_size, &out, replacement) == 0) {
                    i = (size_t)(close + 1 - expr);
                    *changed_out = 1;
                    continue;
                }
            }
            while (start < i) {
                if (out + 1U >= buffer_size) return -1;
                buffer[out++] = expr[start++];
            }
            buffer[out] = '\0';
            continue;
        }
        if (out + 1U >= buffer_size) {
            return -1;
        }
        buffer[out++] = ch;
        buffer[out] = '\0';
        i += 1U;
    }
    return 0;
}

static int ir_parse_exact_call(const char *expr,
                               char *name,
                               size_t name_size,
                               char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY],
                               size_t *arg_count_out) {
    const char *cursor = ir_skip_spaces(expr);
    const char *name_start = cursor;
    const char *open;
    const char *close = 0;

    if (!((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') || *cursor == '_')) {
        return -1;
    }
    while (ir_is_identifier_char(*cursor)) {
        cursor += 1;
    }
    if (ir_copy_identifier(name, name_size, name_start, cursor) != 0) {
        return -1;
    }
    cursor = ir_skip_spaces(cursor);
    if (*cursor != '(') {
        return -1;
    }
    open = cursor;
    if (ir_find_matching_paren(open, &close) != 0) {
        return -1;
    }
    cursor = ir_skip_spaces(close + 1);
    if (*cursor != '\0') {
        return -1;
    }
    return ir_split_arguments(open + 1, close, args, arg_count_out);
}

static int ir_collect_inline_body_mappings(const CompilerIr *ir,
                                           const IrInlineFunction *function,
                                           IrInlineMapping *mappings,
                                           size_t *mapping_count,
                                           const char *prefix) {
    size_t i;

    for (i = function->body_start; i < function->body_end; ++i) {
        char name[COMPILER_IR_NAME_CAPACITY];
        char type_text[128];

        if (ir_starts_with(ir->lines[i], "decl local obj ") &&
            ir_parse_decl_type_and_name(ir->lines[i], "decl local obj ", type_text, sizeof(type_text), name, sizeof(name)) == 0) {
            if (ir_add_inline_mapping(mappings, mapping_count, name, prefix, name) != 0) {
                return -1;
            }
        } else if (ir_starts_with(ir->lines[i], "label ") &&
                   ir_copy_last_identifier(ir->lines[i], name, sizeof(name), 0) == 0) {
            if (ir_add_inline_mapping(mappings, mapping_count, name, prefix, name) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int ir_expr_mutates_identifier(const char *expr, const char *name) {
    size_t name_length = rt_strlen(name);
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    while (expr[i] != '\0') {
        if ((in_string || in_char) && expr[i] == '\\' && expr[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && expr[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && expr[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (!in_string && !in_char &&
            (i == 0U || !ir_is_identifier_char(expr[i - 1U])) &&
            rt_strncmp(expr + i, name, name_length) == 0 &&
            !ir_is_identifier_char(expr[i + name_length])) {
            size_t before = i;
            size_t after = i + name_length;

            while (before > 0U && (expr[before - 1U] == ' ' || expr[before - 1U] == '\t')) {
                before -= 1U;
            }
            while (expr[after] == ' ' || expr[after] == '\t') {
                after += 1U;
            }
            if ((before >= 2U &&
                 ((expr[before - 2U] == '+' && expr[before - 1U] == '+') ||
                  (expr[before - 2U] == '-' && expr[before - 1U] == '-'))) ||
                ((expr[after] == '+' && expr[after + 1U] == '+') ||
                 (expr[after] == '-' && expr[after + 1U] == '-'))) {
                return 1;
            }
            i = after;
            continue;
        }
        i += 1U;
    }
    return 0;
}

static int ir_inline_param_is_written(const CompilerIr *ir, const IrInlineFunction *function, const char *param_name) {
    size_t i;

    for (i = function->body_start; i < function->body_end; ++i) {
        if (ir_starts_with(ir->lines[i], "store ")) {
            char name[COMPILER_IR_NAME_CAPACITY];
            const char *expr = 0;
            if (ir_extract_store_parts(ir->lines[i], name, sizeof(name), &expr) == 0 &&
                ir_text_equals(name, param_name)) {
                return 1;
            }
        } else if (ir_starts_with(ir->lines[i], "eval ")) {
            char name[COMPILER_IR_NAME_CAPACITY];
            char op[4];
            const char *rhs = 0;
            const char *expr = ir->lines[i] + 5;
            if (ir_extract_assignment_parts(expr, name, sizeof(name), op, sizeof(op), &rhs) == 0 &&
                ir_text_equals(name, param_name)) {
                return 1;
            }
            if (ir_expr_mutates_identifier(expr, param_name)) {
                return 1;
            }
        }
    }
    return 0;
}

static int ir_append_inline_line(char (*lines)[COMPILER_IR_LINE_CAPACITY], size_t *line_count, const char *line) {
    if (*line_count >= IR_INLINE_EXPANSION_CAPACITY) {
        return -1;
    }
    rt_copy_string(lines[*line_count], COMPILER_IR_LINE_CAPACITY, line);
    *line_count += 1U;
    return 0;
}

static int ir_append_joined_line(char (*lines)[COMPILER_IR_LINE_CAPACITY],
                                 size_t *line_count,
                                 const char *a,
                                 const char *b,
                                 const char *c,
                                 const char *d) {
    size_t offset = 0;

    if (*line_count >= IR_INLINE_EXPANSION_CAPACITY) {
        return -1;
    }
    lines[*line_count][0] = '\0';
    if ((a != 0 && append_text(lines[*line_count], COMPILER_IR_LINE_CAPACITY, &offset, a) != 0) ||
        (b != 0 && append_text(lines[*line_count], COMPILER_IR_LINE_CAPACITY, &offset, b) != 0) ||
        (c != 0 && append_text(lines[*line_count], COMPILER_IR_LINE_CAPACITY, &offset, c) != 0) ||
        (d != 0 && append_text(lines[*line_count], COMPILER_IR_LINE_CAPACITY, &offset, d) != 0)) {
        return -1;
    }
    *line_count += 1U;
    return 0;
}

static int ir_expand_exact_store_call(CompilerIr *ir,
                                      size_t index,
                                      const char *target,
                                      const IrInlineFunction *function,
                                      char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY],
                                      size_t arg_count) {
    IrInlineMapping mappings[IR_INLINE_MAPPING_CAPACITY];
    size_t mapping_count = 0;
    char prefix[64];
    char suffix[32];
    char end_label[COMPILER_IR_NAME_CAPACITY];
    char (*lines)[COMPILER_IR_LINE_CAPACITY];
    size_t line_count = 0;
    size_t required_line_count = 3U; /* scope entry, return label and scope exit */
    size_t i;
    int param_direct[IR_INLINE_PARAM_CAPACITY];

    if (function == 0 || function->expression_only || arg_count != function->param_count) {
        return 0;
    }
    /* Preserve the callee's conversion before assigning to the caller. */
    IrIntegerType result_type;
    if (inline_integer_type(function->result_type, &result_type)) return 0;
    for (i = function->body_start; i < function->body_end; ++i) {
        if (ir_starts_with(ir->lines[i], "decl local_static ")) return 0;
    }
    for (i = index; i > 0; --i) {
        const char *decl = ir->lines[i - 1];
        if (ir_starts_with(decl, "func ")) break;
        if (!ir_starts_with(decl, "decl ")) continue;
        char local[COMPILER_IR_NAME_CAPACITY];
        if (ir_copy_last_identifier(decl, local, sizeof(local), 0)) continue;
        for (size_t j = function->body_start; j < function->body_end; ++j) {
            const char *s = ir->lines[j];
            size_t n = rt_strlen(local);
            while (*s) {
                if (!ir_is_identifier_char(*s)) { ++s; continue; }
                const char *start = s;
                while (ir_is_identifier_char(*s)) ++s;
                if ((size_t)(s - start) == n && !rt_strncmp(start, local, n)) {
                    size_t k = 0;
                    while (k < arg_count && !ir_text_equals(function->params[k].name, local)) ++k;
                    if (k == arg_count) return 0;
                }
            }
        }
    }
    /* Array parameters decay at a call, but not in a local declaration. */
    for (i = 0; i < arg_count; ++i) {
        if (ir_find_separator_outside_quotes(function->params[i].type_text, "[")) return 0;
    }
    rt_copy_string(prefix, sizeof(prefix), "__inl");
    rt_unsigned_to_string((unsigned long long)ir->temp_counter++, suffix, sizeof(suffix));
    rt_copy_string(prefix + rt_strlen(prefix), sizeof(prefix) - rt_strlen(prefix), suffix);
    rt_copy_string(prefix + rt_strlen(prefix), sizeof(prefix) - rt_strlen(prefix), "_");
    rt_copy_string(end_label, sizeof(end_label), prefix);
    rt_copy_string(end_label + rt_strlen(end_label), sizeof(end_label) - rt_strlen(end_label), "end");

    mapping_count = 0;
    for (i = 0; i < function->param_count; ++i) {
        IrInteger literal;
        param_direct[i] = ir_text_equals(function->params[i].type_text, "int") &&
                          ir_expr_is_trivial_value(args[i]) && ir_evaluate_integer(args[i], 0, &literal) == 0 &&
                          literal.type == IR_INT &&
                          !ir_inline_param_is_written(ir, function, function->params[i].name);
        if (param_direct[i]) {
            if (mapping_count >= IR_INLINE_MAPPING_CAPACITY) {
                return 0;
            }
            rt_copy_string(mappings[mapping_count].old_name, sizeof(mappings[mapping_count].old_name), function->params[i].name);
            rt_copy_string(mappings[mapping_count].new_name, sizeof(mappings[mapping_count].new_name), args[i]);
            mappings[mapping_count].replacement = 0;
            mapping_count += 1U;
        } else if (ir_add_inline_mapping(mappings, &mapping_count, function->params[i].name, prefix, function->params[i].name) != 0) {
            return 0;
        } else {
            required_line_count += 2U;
        }
    }
    if (ir_collect_inline_body_mappings(ir, function, mappings, &mapping_count, prefix) != 0) {
        return 0;
    }
    for (i = function->body_start; i < function->body_end; ++i) {
        required_line_count += ir_starts_with(ir->lines[i], "ret ") ? 2U : 1U;
    }
    if (required_line_count > IR_INLINE_EXPANSION_CAPACITY) {
        return 0;
    }
    lines = rt_malloc_array(required_line_count, sizeof(lines[0]));
    if (lines == 0) {
        set_error(ir, "out of memory while expanding inline call");
        return -1;
    }

    if (ir_append_inline_line(lines, &line_count, "scope-enter") != 0) {
        goto fail;
    }
    for (i = 0; i < function->param_count; ++i) {
        int mapping = ir_mapping_index(mappings, mapping_count, function->params[i].name);
        if (param_direct[i]) {
            continue;
        }
        if (mapping < 0 ||
            ir_append_joined_line(lines, &line_count, "decl local obj ", function->params[i].type_text, " ", mappings[mapping].new_name) != 0 ||
            ir_append_joined_line(lines, &line_count, "store ", mappings[mapping].new_name, " <- ", args[i]) != 0) {
            goto fail;
        }
    }

    for (i = function->body_start; i < function->body_end; ++i) {
        char rewritten[COMPILER_IR_LINE_CAPACITY];

        if (ir_starts_with(ir->lines[i], "ret ")) {
            char converted[COMPILER_IR_LINE_CAPACITY];
            size_t used = 0;
            if (ir_rewrite_identifiers(ir->lines[i] + 4, mappings, mapping_count, rewritten, sizeof(rewritten)) != 0 ||
                append_text(converted, sizeof(converted), &used, "(") ||
                append_text(converted, sizeof(converted), &used, function->result_type) ||
                append_text(converted, sizeof(converted), &used, ")(") ||
                append_text(converted, sizeof(converted), &used, rewritten) ||
                append_text(converted, sizeof(converted), &used, ")") ||
                ir_append_joined_line(lines, &line_count, "store ", target, " <- ", converted) != 0 ||
                ir_append_joined_line(lines, &line_count, "jump ", end_label, 0, 0) != 0) {
                goto fail;
            }
            continue;
        }
        if (ir_rewrite_inline_body_line(ir->lines[i], mappings, mapping_count, rewritten, sizeof(rewritten)) != 0 ||
            ir_append_inline_line(lines, &line_count, rewritten) != 0) {
            goto fail;
        }
    }
    if (ir_append_joined_line(lines, &line_count, "label ", end_label, 0, 0) != 0 ||
        ir_append_inline_line(lines, &line_count, "scope-exit") != 0) {
        goto fail;
    }
    if (ir_replace_line_with_lines(ir, index, lines, line_count) != 0) {
        rt_free(lines);
        return -1;
    }
    rt_free(lines);
    return 1;

fail:
    rt_free(lines);
    return 0;
}

static int ir_rewrite_store_expr_line(CompilerIr *ir, size_t index, const char *name, const char *expr) {
    char rewritten[COMPILER_IR_LINE_CAPACITY];
    size_t offset = 0;

    rewritten[0] = '\0';
    if (append_text(rewritten, sizeof(rewritten), &offset, "store ") != 0 ||
        append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
        append_text(rewritten, sizeof(rewritten), &offset, " <- ") != 0 ||
        append_text(rewritten, sizeof(rewritten), &offset, expr) != 0) {
        set_error(ir, "IR instruction text exceeded line capacity");
        return -1;
    }
    return ir_replace_line(ir, index, rewritten);
}

static int ir_inline_rewrite_branch(CompilerIr *ir,
                                    size_t index,
                                    const IrInlineFunction *functions,
                                    size_t function_count) {
    const char *expr_start = ir->lines[index] + 8;
    const char *arrow = ir_find_separator_outside_quotes(expr_start, " -> ");
    char expr[COMPILER_IR_LINE_CAPACITY];
    char label[COMPILER_IR_NAME_CAPACITY];
    char rewritten[COMPILER_IR_LINE_CAPACITY];
    int changed = 0;

    if (arrow == 0 ||
        ir_copy_text_range(expr, sizeof(expr), expr_start, arrow) != 0 ||
        ir_copy_identifier(label, sizeof(label), arrow + 4, arrow + 4 + rt_strlen(arrow + 4)) != 0) {
        return 0;
    }
    if (ir_rewrite_inline_expr_calls(expr, functions, function_count, rewritten, sizeof(rewritten), &changed) != 0) {
        return -1;
    }
    return changed ? ir_rewrite_branch_line(ir, index, rewritten, label) : 0;
}

static int ir_inline_calls(CompilerIr *ir) {
    IrInlineFunction functions[IR_INLINE_FUNCTION_CAPACITY];
    size_t function_count = 0;
    size_t i = 0;

    if (ir_collect_inline_functions(ir, functions, &function_count) != 0) {
        set_error(ir, "failed while collecting inline candidates");
        return -1;
    }
    if (function_count == 0U) {
        return 0;
    }

    while (i < ir->count) {
        char *line = ir->lines[i];

        if (compiler_ir_mentions_volatile(ir, line)) {
            ++i;
            continue;
        }
        if (ir_starts_with(line, "store ")) {
            char target[COMPILER_IR_NAME_CAPACITY];
            const char *expr = 0;

            if (ir_extract_store_parts(line, target, sizeof(target), &expr) == 0) {
                char call_name[COMPILER_IR_NAME_CAPACITY];
                char args[IR_INLINE_PARAM_CAPACITY][COMPILER_IR_LINE_CAPACITY];
                size_t arg_count = 0;
                const IrInlineFunction *function;

                if (ir_parse_exact_call(expr, call_name, sizeof(call_name), args, &arg_count) == 0) {
                    function = ir_find_inline_function(functions, function_count, call_name);
                    if (function != 0 && !function->expression_only) {
                        size_t old_line_count = ir->count;
                        int expanded = ir_expand_exact_store_call(ir, i, target, function, args, arg_count);
                        if (expanded < 0) {
                            return -1;
                        }
                        if (expanded > 0) {
                            size_t added_lines = ir->count - old_line_count;
                            size_t function_index;

                            for (function_index = 0; function_index < function_count; ++function_index) {
                                if (functions[function_index].body_start > i) {
                                    functions[function_index].body_start += added_lines;
                                }
                                if (functions[function_index].body_end > i) {
                                    functions[function_index].body_end += added_lines;
                                }
                            }
                            i += 1U;
                            continue;
                        }
                    }
                }
                {
                    char rewritten[COMPILER_IR_LINE_CAPACITY];
                    int changed = 0;
                    if (ir_rewrite_inline_expr_calls(expr, functions, function_count, rewritten, sizeof(rewritten), &changed) != 0) {
                        return -1;
                    }
                    if (changed && ir_rewrite_store_expr_line(ir, i, target, rewritten) != 0) {
                        return -1;
                    }
                }
            }
            i += 1U;
            continue;
        }

        if (ir_starts_with(line, "eval ")) {
            char rewritten[COMPILER_IR_LINE_CAPACITY];
            int changed = 0;
            if (ir_rewrite_inline_expr_calls(line + 5, functions, function_count, rewritten, sizeof(rewritten), &changed) != 0) {
                return -1;
            }
            if (changed && ir_rewrite_expr_line(ir, i, "eval ", rewritten) != 0) {
                return -1;
            }
            i += 1U;
            continue;
        }

        if (ir_starts_with(line, "brfalse ")) {
            if (ir_inline_rewrite_branch(ir, i, functions, function_count) != 0) {
                return -1;
            }
            i += 1U;
            continue;
        }

        if (ir_starts_with(line, "ret ")) {
            char rewritten[COMPILER_IR_LINE_CAPACITY];
            int changed = 0;
            if (ir_rewrite_inline_expr_calls(line + 4, functions, function_count, rewritten, sizeof(rewritten), &changed) != 0) {
                return -1;
            }
            if (changed && ir_rewrite_expr_line(ir, i, "ret ", rewritten) != 0) {
                return -1;
            }
            i += 1U;
            continue;
        }

        i += 1U;
    }
    return 0;
}

static int emit_line(CompilerIr *ir, const char *lhs, const char *mid, const char *rhs, const char *tail) {
    char *line;

    if (ir_reserve_lines(ir, ir->count + 1U) != 0) {
        return -1;
    }

    line = ir_build_line(ir, lhs, mid, rhs, tail);
    if (line == 0) {
        return -1;
    }

    ir->lines[ir->count] = line;
    ir->count += 1U;
    return 0;
}

static void format_type(const CompilerType *type, char *buffer, size_t buffer_size) {
    size_t i;
    const char *base = "int";

    if (type->base == COMPILER_BASE_VOID) {
        base = "void";
    } else if (type->base == COMPILER_BASE_CHAR) {
        base = type->is_bool ? "_Bool" : "char";
    } else if (type->base == COMPILER_BASE_DOUBLE) {
        base = "double";
    } else if (type->base == COMPILER_BASE_STRUCT) {
        base = "struct";
    } else if (type->base == COMPILER_BASE_UNION) {
        base = "union";
    } else if (type->base == COMPILER_BASE_ENUM) {
        base = "enum";
    } else if (type->base == COMPILER_BASE_INT) {
        if (type->scalar_bytes >= 16U) {
            base = "__int128";
        } else if (type->scalar_bytes >= 8U) {
            base = "long";
        } else if (type->scalar_bytes == 2U) {
            base = "short";
        }
    }

    buffer[0] = '\0';
    if (type->is_unsigned) {
        rt_copy_string(buffer, buffer_size, "unsigned ");
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), base);
    } else {
        rt_copy_string(buffer, buffer_size, base);
    }

    if ((type->base == COMPILER_BASE_STRUCT || type->base == COMPILER_BASE_UNION || type->base == COMPILER_BASE_ENUM) &&
        type->aggregate_name[0] != '\0' &&
        rt_strlen(buffer) + 1U + rt_strlen(type->aggregate_name) < buffer_size) {
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), ":");
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), type->aggregate_name);
    }

    if (type->is_array && type->pointer_to_array && rt_strlen(buffer) + 3U < buffer_size) {
        char digits[32];
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
        if (type->array_length > 0ULL) {
            rt_unsigned_to_string(type->array_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
        }
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        if (type->array_inner_length > 0ULL && type->array_stride > type->array_inner_length &&
            type->array_stride % type->array_inner_length == 0ULL) {
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_inner_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_stride / type->array_inner_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        } else if (type->array_stride > 0ULL) {
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_stride, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        }
    }

    for (i = 0; i < (size_t)type->pointer_depth && rt_strlen(buffer) + 2U < buffer_size; ++i) {
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "*");
    }

    if (type->is_array && !type->pointer_to_array && rt_strlen(buffer) + 3U < buffer_size) {
        char digits[32];
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
        if (type->array_length > 0ULL) {
            rt_unsigned_to_string(type->array_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
        }
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        if (type->array_inner_length > 0ULL && type->array_stride > type->array_inner_length &&
            type->array_stride % type->array_inner_length == 0ULL) {
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_inner_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_stride / type->array_inner_length, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        } else if (type->array_stride > 0ULL) {
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "[");
            rt_unsigned_to_string(type->array_stride, digits, sizeof(digits));
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
            rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "]");
        }
    }
}

void compiler_ir_init(CompilerIr *ir) {
    rt_memset(ir, 0, sizeof(*ir));
    rt_arena_init(&ir->storage, 16384);
    compiler_ir_mark_volatile(ir, "volatile");
}

void compiler_ir_reset(CompilerIr *ir) {
    rt_arena_reset(&ir->storage);
    ir->count = 0;
    ir->instructions = 0;
    ir->temp_counter = ir->label_counter = ir->disabled_optimizations = 0;
    ir->error_message[0] = '\0';
    rt_memset(ir->volatile_names, 0, sizeof(ir->volatile_names));
    rt_memset(ir->volatile_members, 0, sizeof(ir->volatile_members));
    compiler_ir_mark_volatile(ir, "volatile");
}

void compiler_ir_destroy(CompilerIr *ir) {
    if (ir == 0) {
        return;
    }
    rt_arena_destroy(&ir->storage);
    rt_free(ir->lines);
    rt_memset(ir, 0, sizeof(*ir));
}

static void ir_format_signed_value(long long value, char *buffer, size_t buffer_size) {
    if (value < 0) {
        buffer[0] = '-';
        rt_unsigned_to_string(0ULL - (unsigned long long)value, buffer + 1, buffer_size > 0 ? buffer_size - 1U : 0U);
    } else {
        rt_unsigned_to_string((unsigned long long)value, buffer, buffer_size);
    }
}

static int ir_copy_identifier(char *buffer, size_t buffer_size, const char *start, const char *end) {
    size_t length = 0;

    while (start < end && length + 1U < buffer_size) {
        buffer[length++] = *start++;
    }
    buffer[length] = '\0';
    return (start == end && length > 0U) ? 0 : -1;
}

static int ir_starts_block_boundary(const char *line) {
    return ir_starts_with(line, "func ") ||
           ir_starts_with(line, "endfunc ") ||
           ir_starts_with(line, "label ") ||
           ir_starts_with(line, "switch ") ||
           ir_starts_with(line, "case ") ||
           ir_text_equals(line, "default") ||
           ir_starts_with(line, "endswitch");
}

static const char *ir_trim_trailing_spaces(const char *start, const char *end) {
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) {
        end -= 1;
    }
    return end;
}

static int ir_strip_outer_parens(const char *expr, char *buffer, size_t buffer_size) {
    const char *start = ir_skip_spaces(expr);
    const char *end = ir_trim_trailing_spaces(start, start + rt_strlen(start));
    const char *cursor;
    int depth = 0;
    int in_string = 0;
    int in_char = 0;

    if (end <= start + 1 || *start != '(' || end[-1] != ')') {
        return 0;
    }

    for (cursor = start; cursor < end; ++cursor) {
        if ((in_string || in_char) && *cursor == '\\' && cursor + 1 < end) {
            cursor += 1;
            continue;
        }
        if (!in_char && *cursor == '"') {
            in_string = !in_string;
            continue;
        }
        if (!in_string && *cursor == '\'') {
            in_char = !in_char;
            continue;
        }
        if (in_string || in_char) {
            continue;
        }
        if (*cursor == '(') {
            depth += 1;
        } else if (*cursor == ')') {
            depth -= 1;
            if (depth == 0 && cursor + 1 < end) {
                return 0;
            }
        }
    }

    if (depth != 0) {
        return 0;
    }

    start = ir_skip_spaces(start + 1);
    end = ir_trim_trailing_spaces(start, end - 1);
    return ir_copy_identifier(buffer, buffer_size, start, end) == 0 ? 1 : -1;
}

int ir_value_precedence(const char *op) {
    if (ir_text_equals(op, "||")) return 1;
    if (ir_text_equals(op, "&&")) return 2;
    if (ir_text_equals(op, "|")) return 3;
    if (ir_text_equals(op, "^")) return 4;
    if (ir_text_equals(op, "&")) return 5;
    if (ir_text_equals(op, "==") || ir_text_equals(op, "!=")) return 6;
    if (ir_text_equals(op, "<") || ir_text_equals(op, ">") || ir_text_equals(op, "<=") || ir_text_equals(op, ">=")) return 7;
    if (ir_text_equals(op, "<<") || ir_text_equals(op, ">>")) return 8;
    if (ir_text_equals(op, "+") || ir_text_equals(op, "-")) return 9;
    if (ir_text_equals(op, "*") || ir_text_equals(op, "/") || ir_text_equals(op, "%")) return 10;
    return 0;
}

int ir_find_top_level_conditional(const char *expr, const char **question_out, const char **colon_out) {
    size_t i = 0;
    int paren_depth = 0;
    int bracket_depth = 0;
    int brace_depth = 0;
    int conditional_depth = 0;
    int in_string = 0;
    int in_char = 0;
    const char *question = 0;

    while (expr[i] != '\0') {
        if ((in_string || in_char) && expr[i] == '\\' && expr[i + 1] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && expr[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && expr[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (in_string || in_char) {
            i += 1U;
            continue;
        }

        if (expr[i] == '(') {
            paren_depth += 1;
        } else if (expr[i] == ')') {
            if (paren_depth > 0) {
                paren_depth -= 1;
            }
        } else if (expr[i] == '[') {
            bracket_depth += 1;
        } else if (expr[i] == ']') {
            if (bracket_depth > 0) {
                bracket_depth -= 1;
            }
        } else if (expr[i] == '{') {
            brace_depth += 1;
        } else if (expr[i] == '}') {
            if (brace_depth > 0) {
                brace_depth -= 1;
            }
        } else if (paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
            if (expr[i] == '?') {
                if (question == 0) {
                    question = expr + i;
                } else {
                    conditional_depth += 1;
                }
            } else if (expr[i] == ':' && question != 0) {
                if (conditional_depth == 0) {
                    *question_out = question;
                    *colon_out = expr + i;
                    return 0;
                }
                conditional_depth -= 1;
            }
        }
        i += 1U;
    }

    return -1;
}

static int ir_try_simplify_conditional_expr(const char *expr, char *buffer, size_t buffer_size) {
    const char *question = 0;
    const char *colon = 0;
    const char *condition_start;
    const char *condition_end;
    const char *true_start;
    const char *true_end;
    const char *false_start;
    const char *false_end;
    char condition[COMPILER_IR_LINE_CAPACITY];
    char true_expr[COMPILER_IR_LINE_CAPACITY];
    char false_expr[COMPILER_IR_LINE_CAPACITY];
    char normalized_true[COMPILER_IR_LINE_CAPACITY];
    char normalized_false[COMPILER_IR_LINE_CAPACITY];

    if (ir_find_top_level_conditional(expr, &question, &colon) != 0) {
        return 0;
    }

    condition_start = ir_skip_spaces(expr);
    condition_end = ir_trim_trailing_spaces(condition_start, question);
    true_start = ir_skip_spaces(question + 1);
    true_end = ir_trim_trailing_spaces(true_start, colon);
    false_start = ir_skip_spaces(colon + 1);
    false_end = ir_trim_trailing_spaces(false_start, false_start + rt_strlen(false_start));

    if (ir_copy_identifier(condition, sizeof(condition), condition_start, condition_end) != 0 ||
        ir_copy_identifier(true_expr, sizeof(true_expr), true_start, true_end) != 0 ||
        ir_copy_identifier(false_expr, sizeof(false_expr), false_start, false_end) != 0) {
        return 0;
    }
    if (ir_expr_has_side_effect_risk(condition)) {
        return 0;
    }
    if (ir_normalize_expr_text(true_expr, normalized_true, sizeof(normalized_true)) != 0 ||
        ir_normalize_expr_text(false_expr, normalized_false, sizeof(normalized_false)) != 0) {
        return 0;
    }
    if (ir_text_equals(normalized_true, normalized_false) && ir_expr_is_trivial_value(normalized_true)) {
        rt_copy_string(buffer, buffer_size, normalized_true);
        return 1;
    }

    return 0;
}

/* The rightmost binary operator of lowest precedence is the root. Never
   split across a comma, assignment or conditional, or inside a group. */
static const IrOperand *ir_expression_root(const IrOperand *first) {
    const IrOperand *root = 0;
    int have_value = 0, logical = 0;
    for (const IrOperand *v = first; v && v->next; v = v->next) {
        if (v->token.kind != EXPR_TOKEN_PUNCT) {
            have_value = 1;
            continue;
        }
        if (v->match && v->match->end > v->end) {
            v = v->match;
            have_value = 1;
            continue;
        }
        const char *text = v->token.text;
        if (*text == '?' || *text == ',' || assignment_token(v)) return 0;
        if (v->precedence && have_value) {
            if (v->precedence <= 2 && ++logical > 4) return 0;
            if (!root || v->precedence <= root->precedence) root = v;
        }
        have_value = 0;
    }
    return root;
}

static int ir_try_simplify_identity_expr(const char *expr, const IrOperand *root,
                                        const IrOptimizerState *state, char *buffer, size_t buffer_size) {
    const char *op = root->token.text;
    const char *position = root->end - rt_strlen(op);
    const char *lhs_start;
    const char *lhs_end;
    const char *rhs_start;
    const char *rhs_end;
    char lhs[COMPILER_IR_LINE_CAPACITY];
    char rhs[COMPILER_IR_LINE_CAPACITY];
    long long lhs_value = 0;
    long long rhs_value = 0;
    int lhs_is_constant;
    int rhs_is_constant;

    lhs_start = ir_skip_spaces(expr);
    lhs_end = ir_trim_trailing_spaces(lhs_start, position);
    rhs_start = ir_skip_spaces(position + rt_strlen(op));
    rhs_end = ir_trim_trailing_spaces(rhs_start, rhs_start + rt_strlen(rhs_start));

    if (ir_copy_identifier(lhs, sizeof(lhs), lhs_start, lhs_end) != 0 ||
        ir_copy_identifier(rhs, sizeof(rhs), rhs_start, rhs_end) != 0) {
        return 0;
    }
    /* A unary sign after a cast is not a binary arithmetic identity. */
    if ((*op == '-' || *op == '+' || *op == '*') && lhs_end > lhs_start && lhs_end[-1] == ')') {
        const char *p = lhs_end - 1;
        while (p > lhs_start && (ir_is_identifier_char(p[-1]) || p[-1] == '*' || p[-1] == ' ')) --p;
        if (p > lhs_start && p[-1] == '(' && (p == lhs_start + 1 || !ir_is_identifier_char(p[-2])))
            return 0;
    }

    /* Bound recursive scratch space on long left-associative chains.
       Constant evaluation and the outer identity are still attempted. */
    if (state->simplify_depth < 16) {
        IrOptimizerState nested = *state;
        ++nested.simplify_depth;
        char optimized_lhs[COMPILER_IR_LINE_CAPACITY];
        char optimized_rhs[COMPILER_IR_LINE_CAPACITY];
        long long nested_value = 0;
        int nested_changed = 0;
        int nested_constant = 0;

        if (ir_optimize_expr(lhs, 0, &nested, optimized_lhs, sizeof(optimized_lhs), &nested_changed, &nested_constant, &nested_value) == 0 &&
            (nested_changed || nested_constant) &&
            !ir_expr_text_equals(lhs, optimized_lhs) &&
            ir_expr_is_trivial_value(optimized_lhs)) {
            size_t offset = 0;
            buffer[0] = '\0';
            if (append_text(buffer, buffer_size, &offset, optimized_lhs) != 0 ||
                append_text(buffer, buffer_size, &offset, " ") != 0 ||
                append_text(buffer, buffer_size, &offset, op) != 0 ||
                append_text(buffer, buffer_size, &offset, " ") != 0 ||
                append_text(buffer, buffer_size, &offset, rhs) != 0) {
                return -1;
            }
            return 1;
        }

        nested_changed = 0;
        nested_constant = 0;
        nested_value = 0;
        if (ir_optimize_expr(rhs, 0, &nested, optimized_rhs, sizeof(optimized_rhs), &nested_changed, &nested_constant, &nested_value) == 0 &&
            (nested_changed || nested_constant) &&
            !ir_expr_text_equals(rhs, optimized_rhs) &&
            ir_expr_is_trivial_value(optimized_rhs)) {
            size_t offset = 0;
            buffer[0] = '\0';
            if (append_text(buffer, buffer_size, &offset, lhs) != 0 ||
                append_text(buffer, buffer_size, &offset, " ") != 0 ||
                append_text(buffer, buffer_size, &offset, op) != 0 ||
                append_text(buffer, buffer_size, &offset, " ") != 0 ||
                append_text(buffer, buffer_size, &offset, optimized_rhs) != 0) {
                return -1;
            }
            return 1;
        }
    }

    lhs_is_constant = ir_evaluate_constant_expression(lhs, state, &lhs_value) == 0;
    rhs_is_constant = ir_evaluate_constant_expression(rhs, state, &rhs_value) == 0;

    if (ir_expr_text_equals(lhs, rhs) && ir_expr_is_trivial_value(lhs)) {
        if (ir_text_equals(op, "-") || ir_text_equals(op, "^")) {
            rt_copy_string(buffer, buffer_size, "0");
            return 1;
        }
        if (ir_text_equals(op, "&") || ir_text_equals(op, "|")) {
            rt_copy_string(buffer, buffer_size, lhs);
            return 1;
        }
        if (ir_text_equals(op, "==") || ir_text_equals(op, "<=") || ir_text_equals(op, ">=")) {
            rt_copy_string(buffer, buffer_size, "1");
            return 1;
        }
        if (ir_text_equals(op, "!=") || ir_text_equals(op, "<") || ir_text_equals(op, ">")) {
            rt_copy_string(buffer, buffer_size, "0");
            return 1;
        }
    }

    if (ir_text_equals(op, "&&") && lhs_is_constant && lhs_value == 0) {
        rt_copy_string(buffer, buffer_size, "0");
        return 1;
    }
    if (ir_text_equals(op, "||") && lhs_is_constant && lhs_value != 0) {
        rt_copy_string(buffer, buffer_size, "1");
        return 1;
    }
    if ((ir_text_equals(op, "+") || ir_text_equals(op, "|") || ir_text_equals(op, "^")) &&
        lhs_is_constant && lhs_value == 0) {
        rt_copy_string(buffer, buffer_size, rhs);
        return 1;
    }
    if ((ir_text_equals(op, "*") || ir_text_equals(op, "&")) &&
        lhs_is_constant && lhs_value == 0 && ir_expr_is_trivial_value(rhs)) {
        rt_copy_string(buffer, buffer_size, "0");
        return 1;
    }
    if (ir_expr_is_trivial_value(lhs)) {
        if (ir_text_equals(op, "&&") && rhs_is_constant && rhs_value == 0) {
            rt_copy_string(buffer, buffer_size, "0");
            return 1;
        }
        if (ir_text_equals(op, "||") && rhs_is_constant && rhs_value != 0) {
            rt_copy_string(buffer, buffer_size, "1");
            return 1;
        }
    }
    if ((ir_text_equals(op, "+") || ir_text_equals(op, "-") || ir_text_equals(op, "|") ||
         ir_text_equals(op, "^") || ir_text_equals(op, "<<") || ir_text_equals(op, ">>")) &&
        rhs_is_constant && rhs_value == 0) {
        rt_copy_string(buffer, buffer_size, lhs);
        return 1;
    }
    if ((ir_text_equals(op, "*") || ir_text_equals(op, "&")) &&
        rhs_is_constant && rhs_value == 0 && ir_expr_is_trivial_value(lhs)) {
        rt_copy_string(buffer, buffer_size, "0");
        return 1;
    }
    if (ir_text_equals(op, "*") && lhs_is_constant && lhs_value == 1) {
        rt_copy_string(buffer, buffer_size, rhs);
        return 1;
    }
    if (ir_text_equals(op, "*") && rhs_is_constant && rhs_value == 1) {
        rt_copy_string(buffer, buffer_size, lhs);
        return 1;
    }
    if (ir_text_equals(op, "/") && rhs_is_constant && rhs_value == 1) {
        rt_copy_string(buffer, buffer_size, lhs);
        return 1;
    }
    return 0;
}

static int ir_normalize_expr_text(const char *expr, char *buffer, size_t buffer_size) {
    const char *start = ir_skip_spaces(expr != 0 ? expr : "");
    const char *end = ir_trim_trailing_spaces(start, start + rt_strlen(start));
    char current[COMPILER_IR_LINE_CAPACITY];

    if (start == end || ir_copy_identifier(current, sizeof(current), start, end) != 0) {
        return -1;
    }

    for (;;) {
        char simplified[COMPILER_IR_LINE_CAPACITY];
        int result = ir_strip_outer_parens(current, simplified, sizeof(simplified));

        if (result < 0) {
            return -1;
        }
        if (result == 0) {
            break;
        }
        rt_copy_string(current, sizeof(current), simplified);
    }

    rt_copy_string(buffer, buffer_size, current);
    return 0;
}

static int ir_expr_is_trivial_value(const char *expr) {
    char normalized[COMPILER_IR_LINE_CAPACITY];
    IrConstParser parser;
    parser.operand = 0;

    if (ir_normalize_expr_text(expr, normalized, sizeof(normalized)) != 0) {
        return 0;
    }

    parser.cursor = normalized;
    parser.state = 0;
    ir_const_next(&parser);
    if (parser.current.kind != IR_CONST_TOKEN_IDENTIFIER &&
        parser.current.kind != IR_CONST_TOKEN_NUMBER &&
        parser.current.kind != IR_CONST_TOKEN_CHAR) {
        return 0;
    }
    ir_const_next(&parser);
    return parser.current.kind == IR_CONST_TOKEN_EOF;
}

static int ir_expr_text_equals(const char *lhs, const char *rhs) {
    char left[COMPILER_IR_LINE_CAPACITY];
    char right[COMPILER_IR_LINE_CAPACITY];

    if (ir_normalize_expr_text(lhs, left, sizeof(left)) != 0 ||
        ir_normalize_expr_text(rhs, right, sizeof(right)) != 0) {
        return 0;
    }
    return ir_text_equals(left, right);
}

static int ir_assignment_is_noop(const char *name, const char *expr) {
    return name != 0 && expr != 0 && ir_expr_text_equals(name, expr);
}

static int ir_optimize_expr(const char *expr, const IrOperand *first,
                                 const IrOptimizerState *state,
                                 char *buffer,
                                 size_t buffer_size,
                                 int *changed_out,
                                 int *constant_out,
                                 long long *value_out) {
    char current[COMPILER_IR_LINE_CAPACITY];
    IrOptimizerState cautious_state;
    const IrOptimizerState *effective_state = state;
    int changed = 0;
    int local_change;

    if (changed_out != 0) {
        *changed_out = 0;
    }
    if (constant_out != 0) {
        *constant_out = 0;
    }

    expr = ir_skip_spaces(expr != 0 ? expr : "");
    if (state != 0 && ir_expr_has_side_effect_risk(expr)) {
        cautious_state = *state;
        cautious_state.local_value_count = 0;
        effective_state = &cautious_state;
    }
    if (ir_copy_identifier(current,
                           sizeof(current),
                           expr,
                           ir_trim_trailing_spaces(expr, expr + rt_strlen(expr))) != 0) {
        return -1;
    }

    do {
        local_change = 0;

        IrInteger integer;
        if ((first ? ir_evaluate_operands(first, effective_state, &integer) :
                     ir_evaluate_integer(current, effective_state, &integer)) == 0) {
            *value_out = integer.value;
            ir_format_integer(integer, buffer, buffer_size);
            if (changed_out != 0) {
                *changed_out = 1;
            }
            if (constant_out != 0) {
                *constant_out = 1;
            }
            return 0;
        }
        if (!first) {
            expr = current;
            first = ir_expression_operands(&state->ir->storage, current);
            if (!first) {
                set_error(state->ir, "out of memory decoding rewritten expression");
                return -1;
            }
        }
        if (!first->next || first->next->token.kind == EXPR_TOKEN_EOF) break;
        const IrOperand *root = ir_expression_root(first);
        int wrapped = first->token.kind == EXPR_TOKEN_PUNCT && *first->token.text == '(' &&
                      first->match && first->match->next && first->match->next->token.kind == EXPR_TOKEN_EOF;
        first = 0;

        if (wrapped) {
            char simplified[COMPILER_IR_LINE_CAPACITY];
            int result = ir_strip_outer_parens(current, simplified, sizeof(simplified));
            if (result < 0) {
                return -1;
            }
            if (result > 0) {
                rt_copy_string(current, sizeof(current), simplified);
                changed = 1;
                local_change = 1;
                continue;
            }
        }

        if (!root) {
            char simplified[COMPILER_IR_LINE_CAPACITY];
            int result = ir_try_simplify_conditional_expr(current, simplified, sizeof(simplified));
            if (result < 0) {
                return -1;
            }
            if (result > 0) {
                rt_copy_string(current, sizeof(current), simplified);
                changed = 1;
                local_change = 1;
                continue;
            }
        } else if (*root->token.text != '%') {
            char simplified[COMPILER_IR_LINE_CAPACITY];
            int result = ir_try_simplify_identity_expr(expr, root, effective_state, simplified, sizeof(simplified));
            if (result < 0) {
                return -1;
            }
            if (result > 0) {
                rt_copy_string(current, sizeof(current), simplified);
                changed = 1;
                local_change = 1;
            }
        }
    } while (local_change);

    rt_copy_string(buffer, buffer_size, current);
    if (changed_out != 0) {
        *changed_out = changed;
    }
    return 0;
}

static void ir_clear_local_values(IrOptimizerState *state) {
    state->local_value_count = 0;
}

static void ir_invalidate_local_value(IrOptimizerState *state, const char *name) {
    size_t i;
    size_t j = 0;

    for (i = 0; i < state->local_value_count; ++i) {
        if (!ir_text_equals(state->local_values[i].name, name)) {
            if (j != i) {
                state->local_values[j] = state->local_values[i];
            }
            j += 1U;
        }
    }
    state->local_value_count = j;
}

static int ir_set_tracked_value(IrTrackedValue *values, size_t *count, const char *name, IrInteger integer) {
    size_t i;

    for (i = 0; i < *count; ++i) {
        if (ir_text_equals(values[i].name, name)) {
            values[i].integer = integer;
            return 0;
        }
    }

    if (*count >= COMPILER_IR_TRACKED_VALUE_CAPACITY) {
        return -1;
    }

    rt_copy_string(values[*count].name, sizeof(values[*count].name), name);
    values[*count].integer = integer;
    *count += 1U;
    return 0;
}

static IrScalar ir_scalar(const char *type) {
    if (ir_text_equals(type, "int")) return IR_I32;
    if (ir_text_equals(type, "unsigned int")) return IR_U32;
    if (ir_text_equals(type, "char")) return IR_I8;
    if (ir_text_equals(type, "unsigned char")) return IR_U8;
    if (ir_text_equals(type, "short")) return IR_I16;
    if (ir_text_equals(type, "unsigned short")) return IR_U16;
    if (ir_text_equals(type, "long")) return IR_I64;
    if (ir_text_equals(type, "unsigned long")) return IR_U64;
    if (ir_text_equals(type, "double")) return IR_F64;
    if (rt_find_byte(type, rt_strlen(type), '*') < rt_strlen(type)) return IR_POINTER;
    if (ir_starts_with(type, "struct:") || ir_starts_with(type, "union:")) return IR_OBJECT;
    return IR_UNKNOWN;
}

static char *ir_span(CompilerIr *ir, const char *start, const char *end) {
    size_t n = (size_t)(end - start);
    char *text = rt_arena_alloc(&ir->storage, n + 1);
    if (!text) return 0;
    memcpy(text, start, n);
    text[n] = '\0';
    return text;
}

static int ir_decode_line(CompilerIr *ir, IrInstruction *op, const char *line) {
    op->line = line;
    if (ir_starts_with(line, "label ")) {
        op->op = IR_LABEL;
        op->name = line + 6;
    } else if (ir_starts_with(line, "jump ")) {
        op->op = IR_JUMP;
        op->name = line + 5;
    } else if (ir_starts_with(line, "brfalse ")) {
        const char *arrow = ir_find_separator_outside_quotes(line + 8, " -> ");
        if (!arrow) return -1;
        op->op = IR_BRANCH;
        op->name = arrow + 4;
        op->expression = ir_span(ir, line + 8, arrow);
        if (!op->expression) return -1;
    } else if (ir_starts_with(line, "decl ")) {
        op->op = IR_DECL;
        op->name = line + rt_strlen(line);
        while (op->name > line && op->name[-1] != ' ') --op->name;
        const char *type = line + 5;
        if (ir_starts_with(type, "local ")) op->storage = IR_LOCAL;
        else if (ir_starts_with(type, "param ")) op->storage = IR_PARAM;
        else if (ir_starts_with(type, "local_static ")) op->storage = IR_STATIC_LOCAL;
        else if (ir_starts_with(type, "static ")) op->storage = IR_STATIC;
        else if (ir_starts_with(type, "extern ")) op->storage = IR_EXTERN;
        else if (ir_starts_with(type, "global ")) op->storage = IR_GLOBAL;
        else return -1;
        while (*type && *type != ' ') ++type;
        type = ir_skip_spaces(type);
        op->function = ir_starts_with(type, "func ");
        if (!op->function && !ir_starts_with(type, "obj ")) return -1;
        type += op->function ? 5 : 4;
        if (type >= op->name || !(op->type = ir_span(ir, type, op->name - 1))) return -1;
        if (!op->function && (op->storage == IR_LOCAL || op->storage == IR_PARAM))
            op->scalar = ir_scalar(op->type);
    } else if (ir_starts_with(line, "store ") || ir_starts_with(line, "initg ")) {
        if (line[0] == 's') op->op = IR_STORE;
        op->name = line + 6;
        const char *end = op->name;
        while (ir_is_identifier_char(*end)) ++end;
        if (ir_starts_with(end, " <- ")) {
            op->name = ir_span(ir, op->name, end);
            if (!op->name) return -1;
            op->expression = end + 4;
        }
    } else if (ir_starts_with(line, "eval ")) {
        op->op = IR_EVAL;
        op->expression = line + 5;
    } else if (ir_text_equals(line, "ret") || ir_starts_with(line, "ret ")) {
        op->op = IR_RETURN;
        if (line[3]) op->expression = line + 4;
    } else if (ir_starts_with(line, "scope-enter")) op->op = IR_ENTER;
    else if (ir_starts_with(line, "scope-exit")) op->op = IR_EXIT;
    else if (ir_starts_block_boundary(line)) {
        op->op = IR_BOUNDARY;
        if (ir_starts_with(line, "switch ")) op->expression = line + 7;
        if (ir_starts_with(line, "func ")) {
            const char *end = line + 5;
            while (ir_is_identifier_char(*end)) ++end;
            op->name = ir_span(ir, line + 5, end);
            if (!op->name) return -1;
        }
    }
    if (op->expression) {
        op->operands = ir_expression_operands(&ir->storage, op->expression);
        if (!op->operands) return -1;
    }
    return 0;
}

/* Decode after inlining, when positions are stable. Operands borrow arena
   strings, so rewriting a line cannot invalidate an index entry. */
static IrInstruction *ir_decode(CompilerIr *ir) {
    size_t targets = 0, capacity = 8, function = 0;
    IrInstruction *ops = rt_arena_alloc_array(&ir->storage, ir->count, sizeof(*ops));
    if (!ops) return 0;
    rt_memset(ops, 0, ir->count * sizeof(*ops));
    for (size_t i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];
        IrInstruction *op = &ops[i];
        if (ir_decode_line(ir, op, line)) return 0;
        if (op->op >= IR_BRANCH) ++targets;
    }
    if (!targets) return ops;
    while (capacity < targets * 2) capacity *= 2;
    IrTarget *table = rt_arena_alloc_array(&ir->storage, capacity, sizeof(*table));
    if (!table) return 0;
    rt_memset(table, 0, capacity * sizeof(*table));
    for (size_t i = 0; i < ir->count; ++i) {
        IrInstruction *op = &ops[i];
        if (op->op == IR_BOUNDARY && ir_starts_with(ir->lines[i], "func ")) ++function;
        if (op->op < IR_BRANCH) continue;
        size_t hash = function;
        for (const char *p = op->name; *p; ++p) hash = hash * 33 + (unsigned char)*p;
        IrTarget *slot = &table[hash & (capacity - 1)];
        while (slot->name && (slot->function != function || !ir_text_equals(slot->name, op->name)))
            slot = &table[++hash & (capacity - 1)];
        slot->function = function;
        slot->name = op->name;
        op->target = slot;
        if (op->op != IR_LABEL) ++slot->incoming;
    }
    return ops;
}

static void track_local(IrOptimizerState *state, IrInstruction *store, const char *name, long long value) {
    ir_invalidate_local_value(state, name);
    if (state->disabled & COMPILER_DISABLE_PROPAGATION) return;
    for (const IrInstruction *decl = state->declarations; decl; decl = decl->previous) {
        if (decl->op != IR_DECL || !ir_text_equals(decl->name, name)) continue;
        IrInteger converted = {value, IR_INT};
        switch (decl->scalar) {
            case IR_I8: converted.value = (signed char)value; break;
            case IR_U8: converted.value = (unsigned char)value; break;
            case IR_I16: converted.value = (short)value; break;
            case IR_U16: converted.value = (unsigned short)value; break;
            case IR_I32: converted.value = (int)value; break;
            case IR_U32: converted.value = (unsigned int)value; converted.type = IR_UINT; break;
            case IR_I64: converted.type = IR_LONG; break;
            case IR_U64: converted.type = IR_ULONG; break;
            default: return;
        }
        /* A full table only loses an optimization opportunity. */
        (void)ir_set_tracked_value(state->local_values, &state->local_value_count, name, converted);
        store->constant_target = decl;
        return;
    }
}

static void ir_note_identifiers(unsigned long long *used, const char *line) {
    while (*line) {
        if (!ir_is_identifier_char(*line)) { ++line; continue; }
        unsigned int key = ir_name_key(line);
        used[key / 64] |= 1ULL << (key % 64);
        while (ir_is_identifier_char(*line)) ++line;
    }
}

/* Calls are not the only uses: a function's address can appear in an
   initializer or be passed as a callback. Hash collisions retain code. */
static void ir_discard_unused_statics(CompilerIr *ir) {
    unsigned long long used[64] = {0};
    for (size_t i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];
        if (line && !ir_starts_with(line, "signature ") && !ir_starts_with(line, "func ") && !ir_starts_with(line, "endfunc ") &&
            !ir_starts_with(line, "decl static func ")) ir_note_identifiers(used, line);
    }
    for (size_t i = 1; i < ir->count; ++i) {
        char name[COMPILER_IR_NAME_CAPACITY];
        if (!ir->lines[i] || !ir->lines[i-1] || !ir_starts_with(ir->lines[i], "func ") ||
            ir_parse_function_name(ir->lines[i], name, sizeof(name)) ||
            !ir_line_declares_static_function(ir->lines[i-1], name)) continue;
        unsigned int key = ir_name_key(name);
        if (used[key / 64] & (1ULL << (key % 64))) continue;
        size_t end = i + 1;
        while (end < ir->count && (!ir->lines[end] || !ir_starts_with(ir->lines[end], "endfunc "))) ++end;
        if (end == ir->count) break;
        for (size_t j = i-1; j <= end; ++j) {
            const char *line = ir->lines[j];
            if (line && !ir_starts_with(line, "aggregate ") && !ir_starts_with(line, "member "))
                ir->lines[j] = 0;
        }
        i = end;
    }
}

/* Only discard proven constant stores to unread automatic scalars. Any
   surviving mention (including address-taking) keeps every same-name
   declaration live, even across a branch or a shadowing scope. */
static void ir_discard_unused_constants(CompilerIr *ir, const IrInstruction *ops) {
    for (size_t start = 0; start < ir->count; ++start) {
        if (!ir->lines[start] || !ir_starts_with(ir->lines[start], "func ")) continue;
        unsigned long long used[64] = {0};
        size_t end = start + 1;
        for (; end < ir->count; ++end) {
            const char *line = ir->lines[end];
            if (!line || ops[end].constant_target || ops[end].op == IR_DECL) continue;
            if (ir_starts_with(line, "endfunc ")) break;
            ir_note_identifiers(used, line);
        }
        for (size_t i = start + 1; i < end; ++i) {
            const IrInstruction *decl = ops[i].constant_target;
            if (!decl) continue;
            size_t index = (size_t)(decl - ops);
            if (ir->lines[index] && !ir_starts_with(ir->lines[index], "decl local obj ")) continue;
            unsigned int key = ir_name_key(decl->name);
            if (!(used[key / 64] & (1ULL << (key % 64)))) {
                ir->lines[index] = 0;
                ir->lines[i] = 0;
            }
        }
        start = end;
    }
}

static int ir_rewrite_expr_line(CompilerIr *ir, size_t index, const char *prefix, const char *expr) {
    size_t offset = 0;
    char line[COMPILER_IR_LINE_CAPACITY];

    line[0] = '\0';
    if (append_text(line, sizeof(line), &offset, prefix) != 0 ||
        append_text(line, sizeof(line), &offset, expr) != 0) {
        set_error(ir, "IR instruction text exceeded line capacity");
        return -1;
    }
    return ir_replace_line(ir, index, line);
}

static int ir_rewrite_branch_line(CompilerIr *ir, size_t index, const char *expr, const char *label) {
    size_t offset = 0;
    char line[COMPILER_IR_LINE_CAPACITY];

    line[0] = '\0';
    if (append_text(line, sizeof(line), &offset, "brfalse ") != 0 ||
        append_text(line, sizeof(line), &offset, expr) != 0 ||
        append_text(line, sizeof(line), &offset, " -> ") != 0 ||
        append_text(line, sizeof(line), &offset, label) != 0) {
        set_error(ir, "IR instruction text exceeded line capacity");
        return -1;
    }
    return ir_replace_line(ir, index, line);
}

static int ir_rewrite_jump_line(CompilerIr *ir, size_t index, const char *label) {
    return ir_rewrite_expr_line(ir, index, "jump ", label);
}

static const char *ir_find_separator_outside_quotes(const char *text, const char *separator) {
    const char *last = 0;
    int in_string = 0;
    int in_char = 0;
    size_t i = 0;
    size_t separator_length = rt_strlen(separator);

    while (text[i] != '\0') {
        if ((in_string || in_char) && text[i] == '\\' && text[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && text[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && text[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (!in_string && !in_char) {
            size_t j = 0;
            while (j < separator_length && text[i + j] == separator[j]) {
                j += 1U;
            }
            if (j == separator_length) {
                last = text + i;
            }
        }
        i += 1U;
    }

    return last;
}

static int ir_extract_name_after_prefix(const char *cursor, char *name, size_t name_size, const char *separator, const char **expr_out) {
    const char *name_end = cursor;
    while (ir_is_identifier_char(*name_end)) {
        name_end += 1;
    }
    if (ir_copy_identifier(name, name_size, cursor, name_end) != 0) {
        return -1;
    }
    if (!ir_starts_with(name_end, separator)) {
        return -1;
    }
    *expr_out = name_end + rt_strlen(separator);
    return 0;
}

static int ir_extract_store_parts(const char *line, char *name, size_t name_size, const char **expr_out) {
    return ir_extract_name_after_prefix(line + 6, name, name_size, " <- ", expr_out);
}

static int ir_extract_const_parts(const char *line, char *name, size_t name_size, const char **expr_out) {
    return ir_extract_name_after_prefix(line + 6, name, name_size, " = ", expr_out);
}

static int ir_extract_assignment_parts(const char *expr, char *name, size_t name_size, char *op, size_t op_size, const char **rhs_out) {
    IrConstParser parser;

    parser.operand = 0;
    parser.cursor = expr != 0 ? expr : "";
    parser.state = 0;
    ir_const_next(&parser);
    if (parser.current.kind != IR_CONST_TOKEN_IDENTIFIER) {
        return -1;
    }
    rt_copy_string(name, name_size, parser.current.text);
    ir_const_next(&parser);
    if (parser.current.kind != IR_CONST_TOKEN_PUNCT ||
        !(ir_text_equals(parser.current.text, "=") ||
          ir_text_equals(parser.current.text, "+=") ||
          ir_text_equals(parser.current.text, "-=") ||
          ir_text_equals(parser.current.text, "*=") ||
          ir_text_equals(parser.current.text, "/=") ||
          ir_text_equals(parser.current.text, "%=") ||
          ir_text_equals(parser.current.text, "<<=") ||
          ir_text_equals(parser.current.text, ">>=") ||
          ir_text_equals(parser.current.text, "&=") ||
          ir_text_equals(parser.current.text, "^=") ||
          ir_text_equals(parser.current.text, "|="))) {
        return -1;
    }
    rt_copy_string(op, op_size, parser.current.text);
    *rhs_out = ir_skip_spaces(parser.cursor);
    return **rhs_out == '\0' ? -1 : 0;
}

static int ir_assignment_op_is_noop(const char *op, long long value) {
    if (value == 0 &&
        (ir_text_equals(op, "+=") || ir_text_equals(op, "-=") ||
         ir_text_equals(op, "|=") || ir_text_equals(op, "^=") ||
         ir_text_equals(op, "<<=") || ir_text_equals(op, ">>="))) {
        return 1;
    }
    if (value == 1 && (ir_text_equals(op, "*=") || ir_text_equals(op, "/="))) {
        return 1;
    }

    return 0;
}

typedef struct {
    const char *name;
    IrInstruction *active;
} IrBinding;

typedef struct {
    IrBinding *binding;
    IrInstruction *outer;
    size_t depth;
} IrScopeEntry;

static IrBinding *ir_binding(IrBinding *table, size_t mask, const char *name) {
    size_t bucket = ir_name_key(name) & mask;
    while (table[bucket].name && !ir_text_equals(table[bucket].name, name))
        bucket = (bucket + 1) & mask;
    return &table[bucket];
}

static int punct(const IrOperand *value, const char *op) {
    return value && value->token.kind == EXPR_TOKEN_PUNCT && ir_text_equals(value->token.text, op);
}

static int update_token(const IrOperand *value) {
    return punct(value, "++") || punct(value, "--");
}

static int assignment_token(const IrOperand *value) {
    if (!value || value->token.kind != EXPR_TOKEN_PUNCT) return 0;
    const char *op = value->token.text;
    if (!op[1]) return *op == '=';
    if (*op == '<' || *op == '>') return op[1] == *op && op[2] == '=';
    return op[1] == '=' && *op != '=' && *op != '!';
}

static void ir_reference(IrUsage *usage, size_t index, int discarded) {
    if (usage->last != index) ++usage->uses;
    usage->last = index;
    if (!discarded) usage->used = 1;
}

/* Bind surviving operands in lexical order. Facts belong to declarations,
   not spellings, so a shadowed name cannot inherit a different lifetime. */
static int ir_bind_function(CompilerIr *ir, size_t start, size_t end, size_t declarations) {
    size_t capacity = 4, depth = 0, count = 0;
    while (capacity < 2 * declarations) capacity *= 2;
    IrBinding *table = rt_arena_alloc_array(&ir->storage, capacity, sizeof(*table));
    IrScopeEntry *stack = rt_arena_alloc_array(&ir->storage, declarations, sizeof(*stack));
    IrUsage *usage = rt_arena_alloc_array(&ir->storage, declarations, sizeof(*usage));
    if (!table || (declarations && (!stack || !usage))) return -1;
    rt_memset(table, 0, capacity * sizeof(*table));
    if (declarations) rt_memset(usage, 0, declarations * sizeof(*usage));
    for (size_t i = start; i < end; ++i) {
        IrInstruction *op = &ir->instructions[i];
        if (op->op == IR_ENTER) { ++depth; continue; }
        if (op->op == IR_EXIT) {
            while (count && stack[count-1].depth == depth) {
                --count;
                stack[count].binding->active = stack[count].outer;
            }
            if (depth) --depth;
            continue;
        }
        if (op->op == IR_DECL) {
            IrBinding *slot = ir_binding(table, capacity-1, op->name);
            op->usage = usage++;
            op->usage->declaration = i;
            if (slot->active) {
                slot->active->usage->shadowed = 1;
                op->usage->shadowed = 1;
            }
            stack[count].binding = slot;
            stack[count].outer = slot->active;
            stack[count++].depth = depth;
            slot->name = op->name;
            slot->active = op;
            continue;
        }
        if (!op->operands) continue;
        if (op->op == IR_STORE) {
            IrInstruction *decl = ir_binding(table, capacity-1, op->name)->active;
            if (decl) {
                op->usage = decl->usage;
                ir_reference(op->usage, i, 0);
                ++op->usage->stores;
                op->usage->modified = 1;
            }
        }
        IrOperand *first = op->operands, *prev = 0, *before = 0;
        IrOperand *prefix = 0;
        int discarded = op->op == IR_EVAL && punct(first, "(") && first->next &&
                        ir_text_equals(first->next->token.text, "void") && punct(first->next->next, ")");
        for (IrOperand *v = first; v; before = prev, prev = v, v = v->next) {
            if (!punct(prev, "(")) prefix = prev;
            if (v->token.kind != EXPR_TOKEN_IDENTIFIER || punct(prev, ".") || punct(prev, "->")) continue;
            IrInstruction *decl = ir_binding(table, capacity-1, v->token.text)->active;
            if (!decl) continue;
            v->declaration = decl;
            v->scalar = decl->scalar;
            v->type = decl->type;
            IrUsage *u = decl->usage;
            int ignored = discarded && v == first->next->next->next && !v->next->next &&
                          !compiler_ir_mentions_volatile(ir, v->token.text);
            ir_reference(u, i, ignored);
            if (punct(prev, "&") && (!before || before->token.kind == EXPR_TOKEN_PUNCT) && !punct(before, "]") &&
                !(decl->scalar == IR_POINTER && (punct(v->next, "[") || punct(v->next, "->"))))
                u->address_taken = 1;
            if (punct(prev, "(") && punct(prefix, "&")) u->address_taken = 1;
            IrOperand *after = v->next;
            while (punct(after, ")")) after = after->next;
            int increment = update_token(prefix) || update_token(after);
            int pointee_store = decl->scalar == IR_POINTER && punct(prev, "*") && after == v->next;
            if (increment || (!pointee_store && assignment_token(after))) {
                int direct = v == first || (prev == first && punct(prev, "(") && punct(v->next, ")"));
                int simple_step = (prev == first && update_token(prev) && !v->next->next) ||
                                  (v == first && update_token(v->next) && !v->next->next->next);
                u->modified = 1;
                int pointer_update = decl->scalar == IR_POINTER &&
                    (update_token(v->next) || (update_token(prev) && !punct(v->next, "[") && !punct(v->next, "->")));
                if (!pointer_update && (op->op != IR_EVAL || (increment ? !simple_step : !direct))) u->complex_update = 1;
            } else if (!u->stores) u->before_store = 1;
        }
    }
    return 0;
}

static int ir_group_is_cast(const IrOperand *close, const IrOperand *prev) {
    if (punct(prev, "*")) return 1;
    if (!close->match || !prev || prev->token.kind != EXPR_TOKEN_IDENTIFIER) return 0;
    const char *name = prev->token.text;
    return ir_text_equals(name, "int") || ir_text_equals(name, "long") || ir_text_equals(name, "short") ||
           ir_text_equals(name, "char") || ir_text_equals(name, "signed") || ir_text_equals(name, "unsigned") ||
           ir_text_equals(name, "_Bool") || ir_text_equals(name, "double");
}

static int ir_finalize(CompilerIr *ir, IrInstruction *ops) {
    size_t live = 0, start = 0, declarations = 0;
    ir->instructions = ops;
    for (size_t i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];
        if (!line) continue;
        IrInstruction *op = &ops[live];
        if (ops[i].line != line) {
            IrTarget *target = ops[i].target;
            rt_memset(op, 0, sizeof(*op));
            if (ir_decode_line(ir, op, line)) return -1;
            if (op->op == IR_BRANCH || op->op == IR_JUMP) op->target = target;
        } else if (live != i) *op = ops[i];
        if (op->op == IR_LABEL) op->target->position = live;
        op->previous = op->constant_target = 0;
        ir->lines[live] = ir->lines[i];
        if (op->operands) {
            IrOperand *prev = 0;
            for (IrOperand *v = op->operands; v; prev = v, v = v->next) {
                if (!punct(v->next, "(")) continue;
                if ((punct(v, ")") && !ir_group_is_cast(v, prev)) || punct(v, "]")) op->indirect_call = 1;
                if (v->token.kind == EXPR_TOKEN_IDENTIFIER && !ir_text_equals(v->token.text, "sizeof")) {
                    v->next_call = op->calls;
                    op->calls = v;
                }
            }
        }
        if (ir_starts_with(line, "func ")) {
            start = live + 1;
            declarations = 0;
        } else if (op->op == IR_DECL) ++declarations;
        else if (ir_starts_with(line, "endfunc ") && ir_bind_function(ir, start, live, declarations)) return -1;
        ++live;
    }
    ir->count = live;
    return 0;
}

int compiler_ir_optimize(CompilerIr *ir, unsigned int disabled) {
    IrOptimizerState state;
    IrTrackedValue globals[COMPILER_IR_TRACKED_VALUE_CAPACITY], locals[COMPILER_IR_TRACKED_VALUE_CAPACITY];
    size_t i = 0;

    ir->disabled_optimizations = disabled;
    if (!ir->count) return 0;
    if (!(disabled & COMPILER_DISABLE_INLINE) && ir_inline_calls(ir) != 0) {
        return -1;
    }

    rt_memset(&state, 0, sizeof(state));
    state.ir = ir;
    state.global_constants = globals;
    state.local_values = locals;
    state.disabled = disabled;
    IrInstruction *ops = ir_decode(ir);
    if (!ops) {
        set_error(ir, "failed to index IR operands");
        return -1;
    }
    size_t terminator = ir->count;

    while (i < ir->count) {
        char *line = ir->lines[i];
        IrInstruction *op = &ops[i];
        if (op->op == IR_LABEL) {
            if (terminator < i && ops[terminator].op == IR_JUMP && ops[terminator].target == op->target) {
                ir->lines[terminator] = 0;
                --op->target->incoming;
                terminator = ir->count;
            }
            if (!op->target->incoming) {
                ir->lines[i++] = 0;
                continue;
            }
            terminator = ir->count;
            ir_clear_local_values(&state);
            i += 1U;
            continue;
        }

        if (op->op == IR_ENTER || op->op == IR_EXIT || op->op == IR_BOUNDARY) {
            if (op->op == IR_ENTER) {
                op->previous = state.declarations;
                state.declarations = op;
            } else if (op->op == IR_EXIT) {
                const IrInstruction *scope = state.declarations;
                while (scope && scope->op != IR_ENTER) {
                    ir_invalidate_local_value(&state, scope->name);
                    scope = scope->previous;
                }
                state.declarations = scope ? scope->previous : 0;
            } else if (op->op == IR_BOUNDARY) {
                terminator = ir->count;
                if (ir_starts_with(line, "func ") || ir_starts_with(line, "endfunc "))
                    state.declarations = 0;
            }
            if (op->op == IR_BOUNDARY) ir_clear_local_values(&state);
            i += 1U;
            continue;
        }
        if (terminator < i) {
            if (op->target) --op->target->incoming;
            ir->lines[i++] = 0;
            continue;
        }

        if (ir_starts_with(line, "asm-syscall") || ir_starts_with(line, "asm-pause")) {
            ir_clear_local_values(&state);
            i += 1U;
            continue;
        }

        if (ir_starts_with(line, "const ")) {
            char name[COMPILER_IR_NAME_CAPACITY];
            const char *expr = 0;
            IrInteger integer;

            if (ir_extract_const_parts(line, name, sizeof(name), &expr) == 0 &&
                ir_evaluate_integer(expr, &state, &integer) == 0 &&
                ir_set_tracked_value(state.global_constants, &state.global_constant_count, name, integer) == 0) {
                char number[32];
                char rewritten[COMPILER_IR_LINE_CAPACITY];
                size_t offset = 0;

                ir_format_signed_value(integer.value, number, sizeof(number));
                rewritten[0] = '\0';
                if (append_text(rewritten, sizeof(rewritten), &offset, "const ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, " = ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, number) != 0) {
                    set_error(ir, "IR instruction text exceeded line capacity");
                    return -1;
                }
                if (ir_replace_line(ir, i, rewritten) != 0) {
                    return -1;
                }
            }
            i += 1U;
            continue;
        }

        if (op->op == IR_DECL) {
            op->previous = state.declarations;
            state.declarations = op;
            ir_invalidate_local_value(&state, op->name);
            i += 1U;
            continue;
        }

        /* Address aliases can still refer to volatile storage. */
        if (op->op == IR_RETURN || op->op == IR_JUMP) terminator = i;
        if (op->op >= IR_STORE && op->op <= IR_BRANCH && compiler_ir_mentions_volatile(ir, line)) {
            ir_clear_local_values(&state);
            ++i;
            continue;
        }
        if (op->op == IR_STORE) {
            const char *name = op->name;
            const char *expr = op->expression;
            long long value = 0;
            char optimized_expr[COMPILER_IR_LINE_CAPACITY];
            int expr_changed = 0;
            int expr_constant = 0;
            int parsed_store = expr && rt_strlen(name) < COMPILER_IR_NAME_CAPACITY;
            int optimized_store = 0;
            int effects = !parsed_store || ir_expr_has_side_effect_risk(expr);

            if (parsed_store) {
                optimized_store =
                    ir_optimize_expr(expr, op->operands, &state, optimized_expr, sizeof(optimized_expr), &expr_changed, &expr_constant, &value) == 0;
            }

            if (parsed_store && optimized_store && !expr_constant && ir_assignment_is_noop(name, optimized_expr)) {
                ir->lines[i++] = 0;
                continue;
            }

            if (parsed_store && optimized_store && expr_constant) {
                char number[32];
                char rewritten[COMPILER_IR_LINE_CAPACITY];
                size_t offset = 0;

                rt_copy_string(number, sizeof(number), optimized_expr);
                rewritten[0] = '\0';
                if (append_text(rewritten, sizeof(rewritten), &offset, "store ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, " <- ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, number) != 0) {
                    set_error(ir, "IR instruction text exceeded line capacity");
                    return -1;
                }
                if (ir_replace_line(ir, i, rewritten) != 0) {
                    return -1;
                }
                track_local(&state, &ops[i], name, value);
            } else if (parsed_store && optimized_store && expr_changed) {
                char rewritten[COMPILER_IR_LINE_CAPACITY];
                size_t offset = 0;

                rewritten[0] = '\0';
                if (append_text(rewritten, sizeof(rewritten), &offset, "store ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, " <- ") != 0 ||
                    append_text(rewritten, sizeof(rewritten), &offset, optimized_expr) != 0) {
                    set_error(ir, "IR instruction text exceeded line capacity");
                    return -1;
                }
                if (ir_replace_line(ir, i, rewritten) != 0) {
                    return -1;
                }
                ir_invalidate_local_value(&state, name);
            } else if (parsed_store) {
                ir_invalidate_local_value(&state, name);
            }
            if (effects) {
                ir_clear_local_values(&state);
            }
            i += 1U;
            continue;
        }

        if (op->op == IR_EVAL) {
            const char *expr = op->expression;
            const IrOperand *first = op->operands;
            long long value = 0;
            char optimized_expr[COMPILER_IR_LINE_CAPACITY];
            int expr_changed = 0;
            int expr_constant = 0;

            if (first->token.kind == EXPR_TOKEN_IDENTIFIER && assignment_token(first->next) &&
                first->next->next->token.kind != EXPR_TOKEN_EOF) {
                const char *name = first->token.text;
                const char *op = first->next->token.text;
                const char *rhs = ir_skip_spaces(first->next->end);
                const IrOperand *right = first->next->next;
                int effects = ir_expr_has_side_effect_risk(rhs);
                if (ir_text_equals(op, "=")) {
                    int optimized_rhs =
                        ir_optimize_expr(rhs, right, &state, optimized_expr, sizeof(optimized_expr), &expr_changed, &expr_constant, &value) == 0;

                    if (optimized_rhs && expr_constant) {
                        char number[32];
                        char rewritten[COMPILER_IR_LINE_CAPACITY];
                        size_t offset = 0;

                        rt_copy_string(number, sizeof(number), optimized_expr);
                        rewritten[0] = '\0';
                        if (append_text(rewritten, sizeof(rewritten), &offset, "store ") != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, " <- ") != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, number) != 0) {
                            set_error(ir, "IR instruction text exceeded line capacity");
                            return -1;
                        }
                        if (ir_replace_line(ir, i, rewritten) != 0) {
                            return -1;
                        }
                        track_local(&state, &ops[i], name, value);
                        i += 1U;
                        continue;
                    } else if (optimized_rhs && ir_assignment_is_noop(name, optimized_expr)) {
                        ir->lines[i++] = 0;
                        continue;
                    } else if (optimized_rhs && expr_changed) {
                        char rewritten[COMPILER_IR_LINE_CAPACITY];
                        size_t offset = 0;

                        rewritten[0] = '\0';
                        if (append_text(rewritten, sizeof(rewritten), &offset, "eval ") != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, " = ") != 0 ||
                            append_text(rewritten, sizeof(rewritten), &offset, optimized_expr) != 0) {
                            set_error(ir, "IR instruction text exceeded line capacity");
                            return -1;
                        }
                        if (ir_replace_line(ir, i, rewritten) != 0) {
                            return -1;
                        }
                    }
                } else {
                    IrInteger lhs, rhs_value, result;
                    const char *binary_op = 0;

                    int known = ir_evaluate_operands(right, &state, &rhs_value) == 0;
                    if (known && ir_assignment_op_is_noop(op, rhs_value.value)) {
                        ir->lines[i++] = 0;
                        continue;
                    }
                    if (known && ir_lookup_value(&state, name, &lhs) == 0) {
                        if (ir_text_equals(op, "+=")) binary_op = "+";
                        else if (ir_text_equals(op, "-=")) binary_op = "-";
                        else if (ir_text_equals(op, "*=")) binary_op = "*";
                        else if (ir_text_equals(op, "/=")) binary_op = "/";
                        else if (ir_text_equals(op, "%=")) binary_op = "%";
                        else if (ir_text_equals(op, "<<=")) binary_op = "<<";
                        else if (ir_text_equals(op, ">>=")) binary_op = ">>";
                        else if (ir_text_equals(op, "&=")) binary_op = "&";
                        else if (ir_text_equals(op, "^=")) binary_op = "^";
                        else if (ir_text_equals(op, "|=")) binary_op = "|";
                        if (binary_op != 0 && ir_apply_binary_op(binary_op, lhs, rhs_value, &result) == 0) {
                            char number[32];
                            char rewritten[COMPILER_IR_LINE_CAPACITY];
                            size_t offset = 0;

                            ir_format_integer(result, number, sizeof(number));
                            rewritten[0] = '\0';
                            if (append_text(rewritten, sizeof(rewritten), &offset, "store ") != 0 ||
                                append_text(rewritten, sizeof(rewritten), &offset, name) != 0 ||
                                append_text(rewritten, sizeof(rewritten), &offset, " <- ") != 0 ||
                                append_text(rewritten, sizeof(rewritten), &offset, number) != 0) {
                                set_error(ir, "IR instruction text exceeded line capacity");
                                return -1;
                            }
                            if (ir_replace_line(ir, i, rewritten) != 0) {
                                return -1;
                            }
                            track_local(&state, &ops[i], name, result.value);
                            i += 1U;
                            continue;
                        }
                    }
                }
                ir_invalidate_local_value(&state, name);
                i += 1U;
                if (effects) {
                    ir_clear_local_values(&state);
                }
                continue;
            }

            /* Unclassified statements include indirect writes and increments. */
            ir_clear_local_values(&state);
            if (ir_optimize_expr(expr, first, &state, optimized_expr, sizeof(optimized_expr), &expr_changed, &expr_constant, &value) == 0) {
                if (expr_constant) {
                    if (!ir_expr_has_side_effect_risk(expr)) {
                        ir->lines[i++] = 0;
                        continue;
                    }
                    char number[32];
                    ir_format_signed_value(value, number, sizeof(number));
                    if (ir_rewrite_expr_line(ir, i, "eval ", number) != 0) {
                        return -1;
                    }
                } else if (!ir_expr_has_side_effect_risk(optimized_expr) && ir_expr_is_trivial_value(optimized_expr)) {
                    ir->lines[i++] = 0;
                    continue;
                } else if (expr_changed && ir_rewrite_expr_line(ir, i, "eval ", optimized_expr) != 0) {
                    return -1;
                }
            }
            i += 1U;
            continue;
        }

        if (op->op == IR_JUMP) {
            ir_clear_local_values(&state);
            i += 1U;
            continue;
        }

        if (op->op == IR_RETURN) {
            long long value = 0;
            char optimized_expr[COMPILER_IR_LINE_CAPACITY];
            int expr_changed = 0;
            int expr_constant = 0;

            if (op->expression &&
                ir_optimize_expr(op->expression, op->operands, &state, optimized_expr, sizeof(optimized_expr), &expr_changed, &expr_constant, &value) == 0) {
                if (expr_constant) {
                    if (ir_rewrite_expr_line(ir, i, "ret ", optimized_expr) != 0) {
                        return -1;
                    }
                } else if (expr_changed && ir_rewrite_expr_line(ir, i, "ret ", optimized_expr) != 0) {
                    return -1;
                }
            }
            ir_clear_local_values(&state);
            i += 1U;
            continue;
        }

        if (op->op == IR_BRANCH) {
            const char *label = op->name;
            long long value = 0;
            char optimized_expr[COMPILER_IR_LINE_CAPACITY];
            int expr_changed = 0;
            int expr_constant = 0;

            if (ir_optimize_expr(op->expression, op->operands, &state, optimized_expr, sizeof(optimized_expr), &expr_changed, &expr_constant, &value) == 0) {
                if (expr_constant) {
                    if (value == 0) {
                        if (ir_rewrite_jump_line(ir, i, label) != 0) {
                            return -1;
                        }
                        op->op = IR_JUMP;
                        ir_clear_local_values(&state);
                        continue;
                    }
                    --op->target->incoming;
                    ir->lines[i++] = 0;
                    continue;
                }
                if (expr_changed && ir_rewrite_branch_line(ir, i, optimized_expr, label) != 0) {
                    return -1;
                }
            }

            ir_clear_local_values(&state);
            i += 1U;
            continue;
        }

        i += 1U;
    }

    if (ir->error_message[0]) return -1;
    if (!(disabled & COMPILER_DISABLE_PROPAGATION)) ir_discard_unused_constants(ir, ops);
    if (!(disabled & COMPILER_DISABLE_INLINE)) ir_discard_unused_statics(ir);
    if (ir_finalize(ir, ops)) {
        set_error(ir, "failed to finalize typed IR");
        return -1;
    }
    return 0;
}

int compiler_ir_make_label(CompilerIr *ir, const char *prefix, char *buffer, size_t buffer_size) {
    size_t offset = 0;

    if (append_text(buffer, buffer_size, &offset, prefix != 0 ? prefix : "L") != 0 ||
        append_uint(buffer, buffer_size, &offset, (unsigned long long)ir->label_counter) != 0) {
        set_error(ir, "failed to format IR label");
        return -1;
    }

    ir->label_counter += 1U;
    return 0;
}

int compiler_ir_emit_function_begin(CompilerIr *ir, const char *name, const CompilerType *type) {
    char type_text[64];
    format_type(type, type_text, sizeof(type_text));
    return emit_line(ir, "func ", name, " : ", type_text);
}

int compiler_ir_emit_function_end(CompilerIr *ir, const char *name) {
    return emit_line(ir, "endfunc ", name, 0, 0);
}

int compiler_ir_emit_constant(CompilerIr *ir, const char *name, long long value) {
    char number_text[32];
    ir_format_signed_value(value, number_text, sizeof(number_text));
    return emit_line(ir, "const ", name, " = ", number_text);
}

int compiler_ir_emit_typedef(CompilerIr *ir, const char *name, const CompilerType *type) {
    char text[128];
    format_type(type, text, sizeof(text));
    return emit_line(ir, "typedef ", name, " ", text);
}

int compiler_ir_emit_decl(CompilerIr *ir, const char *storage, int is_function, const CompilerType *type, const char *name) {
    char prefix[128];
    char type_text[64];
    size_t offset = 0;

    if (type->is_volatile) compiler_ir_mark_volatile(ir, name);
    format_type(type, type_text, sizeof(type_text));
    if (append_text(prefix, sizeof(prefix), &offset, "decl ") != 0 ||
        append_text(prefix, sizeof(prefix), &offset, storage) != 0 ||
        append_text(prefix, sizeof(prefix), &offset, " ") != 0 ||
        append_text(prefix, sizeof(prefix), &offset, is_function ? "func" : "obj") != 0 ||
        append_text(prefix, sizeof(prefix), &offset, " ") != 0 ||
        append_text(prefix, sizeof(prefix), &offset, type_text) != 0 ||
        append_text(prefix, sizeof(prefix), &offset, " ") != 0) {
        set_error(ir, "failed to format declaration IR");
        return -1;
    }

    return emit_line(ir, prefix, name, 0, 0);
}

int compiler_ir_emit_assign(CompilerIr *ir, const char *name, const char *expr) {
    return emit_line(ir, "store ", name, " <- ", expr);
}

int compiler_ir_emit_initializer(CompilerIr *ir, const char *name, const char *expr) {
    return emit_line(ir, "initg ", name, " <- ", expr);
}

int compiler_ir_emit_eval(CompilerIr *ir, const char *expr) {
    return emit_line(ir, "eval ", expr, 0, 0);
}

int compiler_ir_emit_return(CompilerIr *ir, const char *expr) {
    if (expr == 0 || expr[0] == '\0') {
        return emit_line(ir, "ret", 0, 0, 0);
    }
    return emit_line(ir, "ret ", expr, 0, 0);
}

int compiler_ir_emit_branch_zero(CompilerIr *ir, const char *expr, const char *label) {
    return emit_line(ir, "brfalse ", expr, " -> ", label);
}

int compiler_ir_emit_jump(CompilerIr *ir, const char *label) {
    return emit_line(ir, "jump ", label, 0, 0);
}

int compiler_ir_emit_label(CompilerIr *ir, const char *label) {
    return emit_line(ir, "label ", label, 0, 0);
}

int compiler_ir_emit_case(CompilerIr *ir, const char *expr) {
    return emit_line(ir, "case ", expr, 0, 0);
}

int compiler_ir_emit_default(CompilerIr *ir) {
    return emit_line(ir, "default", 0, 0, 0);
}

int compiler_ir_emit_note(CompilerIr *ir, const char *keyword, const char *detail) {
    if (detail == 0 || detail[0] == '\0') {
        return emit_line(ir, keyword, 0, 0, 0);
    }
    return emit_line(ir, keyword, " ", detail, 0);
}

int compiler_ir_write_dump(const CompilerIr *ir, int fd) {
    size_t i;
    ToolOutputBuffer output;
    tool_output_buffer_init(&output, fd);

    for (i = 0; i < ir->count; ++i) {
        if (tool_output_buffer_write_cstr(&output, ir->lines[i]) ||
            tool_output_buffer_write_char(&output, '\n')) {
            return -1;
        }
    }

    return tool_output_buffer_flush(&output);
}

const char *compiler_ir_error_message(const CompilerIr *ir) {
    return ir->error_message;
}
