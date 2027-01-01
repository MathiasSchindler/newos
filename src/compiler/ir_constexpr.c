#include "ir_internal.h"
#include <limits.h>

static int ir_parse_conditional_expr(IrConstParser *parser, IrInteger *value_out);

static int ir_parse_punctuator_width(const char *cursor) {
    if ((cursor[0] == '<' && cursor[1] == '<' && cursor[2] == '=') ||
        (cursor[0] == '>' && cursor[1] == '>' && cursor[2] == '=')) {
        return 3;
    }
    if ((cursor[0] == '&' && cursor[1] == '&') ||
        (cursor[0] == '|' && cursor[1] == '|') ||
        (cursor[0] == '=' && cursor[1] == '=') ||
        (cursor[0] == '!' && cursor[1] == '=') ||
        (cursor[0] == '<' && cursor[1] == '=') ||
        (cursor[0] == '>' && cursor[1] == '=') ||
        (cursor[0] == '<' && cursor[1] == '<') ||
        (cursor[0] == '>' && cursor[1] == '>') ||
        (cursor[0] == '&' && cursor[1] == '=') ||
        (cursor[0] == '|' && cursor[1] == '=') ||
        (cursor[0] == '^' && cursor[1] == '=') ||
        (cursor[0] == '+' && cursor[1] == '=') ||
        (cursor[0] == '-' && cursor[1] == '=') ||
        (cursor[0] == '*' && cursor[1] == '=') ||
        (cursor[0] == '/' && cursor[1] == '=') ||
        (cursor[0] == '%' && cursor[1] == '=') ||
        (cursor[0] == '+' && cursor[1] == '+') ||
        (cursor[0] == '-' && cursor[1] == '-')) {
        return 2;
    }
    return 0;
}

static int ir_parse_unsigned_value(const char *text, int base, unsigned long long *value_out) {
    unsigned long long value = 0;
    size_t i = 0;

    while (text[i] != '\0') {
        unsigned int digit;
        char ch = text[i];
        if (ch >= '0' && ch <= '9') {
            digit = (unsigned int)(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            digit = 10U + (unsigned int)(ch - 'a');
        } else if (ch >= 'A' && ch <= 'F') {
            digit = 10U + (unsigned int)(ch - 'A');
        } else {
            break;
        }
        if ((int)digit >= base || value > (ULLONG_MAX - digit) / (unsigned int)base) {
            return -1;
        }
        value = value * (unsigned long long)base + (unsigned long long)digit;
        i += 1U;
    }

    if (!i || text[i]) return -1;
    *value_out = value;
    return 0;
}

static int ir_parse_number_value(const char *text, int uns, int wide, IrInteger *out) {
    unsigned long long magnitude = 0;
    int base = 10;

    if (text == 0 || text[0] == '\0') {
        return -1;
    }
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        if (ir_parse_unsigned_value(text + 2, 16, &magnitude) != 0) {
            return -1;
        }
    } else {
        if (text[0] == '0' && text[1]) {
            base = 8;
        }
        if (ir_parse_unsigned_value(text, base, &magnitude) != 0) {
            return -1;
        }
    }

    if (!wide && magnitude <= INT_MAX) out->type = uns ? IR_UINT : IR_INT;
    else if (!wide && magnitude <= UINT_MAX && (uns || base != 10)) out->type = IR_UINT;
    else if (!uns && magnitude <= LLONG_MAX) out->type = IR_LONG;
    else if (uns || base != 10) out->type = IR_ULONG;
    else return -1;
    out->value = (long long)magnitude;
    return 0;
}

static int ir_hex_digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static char ir_decode_escaped_char(const char **cursor_inout) {
    const char *cursor = *cursor_inout;
    unsigned int value = 0U;
    int digits = 0;
    int hex = 0;

    if (*cursor == 'n') { *cursor_inout = cursor + 1; return '\n'; }
    if (*cursor == 't') { *cursor_inout = cursor + 1; return '\t'; }
    if (*cursor == 'r') { *cursor_inout = cursor + 1; return '\r'; }
    if (*cursor == 'v') { *cursor_inout = cursor + 1; return '\v'; }
    if (*cursor == 'f') { *cursor_inout = cursor + 1; return '\f'; }
    if (*cursor == 'a') { *cursor_inout = cursor + 1; return '\a'; }
    if (*cursor == 'b') { *cursor_inout = cursor + 1; return '\b'; }
    if (*cursor == 'x' || *cursor == 'X') {
        cursor += 1;
        while ((hex = ir_hex_digit_value(*cursor)) >= 0) {
            value = value * 16U + (unsigned int)hex;
            cursor += 1;
            digits += 1;
        }
        *cursor_inout = cursor;
        return digits > 0 ? (char)(unsigned char)value : 'x';
    }
    if (*cursor >= '0' && *cursor <= '7') {
        while (digits < 3 && *cursor >= '0' && *cursor <= '7') {
            value = value * 8U + (unsigned int)(*cursor - '0');
            cursor += 1;
            digits += 1;
        }
        *cursor_inout = cursor;
        return (char)(unsigned char)value;
    }
    *cursor_inout = *cursor != '\0' ? cursor + 1 : cursor;
    return *cursor;
}

void ir_const_next(IrConstParser *parser) {
    if (parser->operand) {
        const IrOperand *item = parser->operand;
        parser->operand = item->next;
        IrConstToken *token = &parser->current;
        token->text[0] = '\0';
        if (item->token.kind == EXPR_TOKEN_EOF) token->kind = IR_CONST_TOKEN_EOF;
        else if (item->token.kind == EXPR_TOKEN_IDENTIFIER || item->token.kind == EXPR_TOKEN_PUNCT) {
            token->kind = item->token.kind == EXPR_TOKEN_IDENTIFIER ? IR_CONST_TOKEN_IDENTIFIER : IR_CONST_TOKEN_PUNCT;
            if (rt_strlen(item->token.text) >= sizeof(token->text)) token->kind = IR_CONST_TOKEN_INVALID;
            else rt_copy_string(token->text, sizeof(token->text), item->token.text);
        } else if ((item->token.kind == EXPR_TOKEN_NUMBER && !item->token.number_is_floating) ||
                   item->token.kind == EXPR_TOKEN_CHAR) {
            token->kind = IR_CONST_TOKEN_NUMBER;
            token->integer.value = item->token.number_value;
            token->integer.type = item->scalar == IR_U64 ? IR_ULONG : item->scalar == IR_I64 ? IR_LONG :
                                  item->scalar == IR_U32 ? IR_UINT : IR_INT;
        } else token->kind = IR_CONST_TOKEN_INVALID;
        return;
    }
    const char *cursor = ir_skip_spaces(parser->cursor);
    size_t length = 0;

    parser->cursor = cursor;
    parser->current.kind = IR_CONST_TOKEN_EOF;
    parser->current.text[0] = '\0';
    parser->current.integer.value = 0;
    parser->current.integer.type = IR_INT;

    if (*cursor == '\0') {
        return;
    }

    if ((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') || *cursor == '_') {
        parser->current.kind = IR_CONST_TOKEN_IDENTIFIER;
        while (((*cursor >= 'a' && *cursor <= 'z') ||
                (*cursor >= 'A' && *cursor <= 'Z') ||
                (*cursor >= '0' && *cursor <= '9') ||
                *cursor == '_') &&
               length + 1U < sizeof(parser->current.text)) {
            parser->current.text[length++] = *cursor++;
        }
        parser->current.text[length] = '\0';
        parser->cursor = cursor;
        return;
    }

    if (*cursor >= '0' && *cursor <= '9') {
        parser->current.kind = IR_CONST_TOKEN_NUMBER;
        if (*cursor == '0' && (cursor[1] == 'x' || cursor[1] == 'X')) {
            if (length + 2U < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
                parser->current.text[length++] = *cursor++;
            } else {
                cursor += 2;
            }
            while (((*cursor >= '0' && *cursor <= '9') ||
                    (*cursor >= 'a' && *cursor <= 'f') ||
                    (*cursor >= 'A' && *cursor <= 'F')) &&
                   length + 1U < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
            }
        } else {
            while (*cursor >= '0' && *cursor <= '9' && length + 1U < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
            }
        }
        parser->current.text[length] = '\0';
        int uns = *cursor == 'u' || *cursor == 'U';
        if (uns) ++cursor;
        int wide = *cursor == 'l' || *cursor == 'L';
        if (wide) {
            char suffix = *cursor++;
            if (*cursor == suffix) ++cursor;
        }
        if (!uns && (*cursor == 'u' || *cursor == 'U')) {
            uns = 1;
            ++cursor;
        }
        if (ir_parse_number_value(parser->current.text, uns, wide, &parser->current.integer) != 0) {
            parser->current.kind = IR_CONST_TOKEN_INVALID;
        }
        parser->cursor = cursor;
        return;
    }

    if (*cursor == '\'') {
        char ch = 0;
        parser->current.kind = IR_CONST_TOKEN_CHAR;
        cursor += 1;
        if (*cursor == '\\' && cursor[1] != '\0') {
            cursor += 1;
            ch = ir_decode_escaped_char(&cursor);
        } else {
            ch = *cursor;
            if (*cursor != '\0') {
                cursor += 1;
            }
        }
        while (*cursor != '\0' && *cursor != '\'') {
            cursor += 1;
        }
        if (*cursor == '\'') {
            cursor += 1;
        }
        parser->current.integer.value = (long long)(unsigned char)ch;
        parser->cursor = cursor;
        return;
    }

    if (*cursor == '"') {
        parser->current.kind = IR_CONST_TOKEN_INVALID;
        parser->cursor = cursor + 1;
        return;
    }

    parser->current.kind = IR_CONST_TOKEN_PUNCT;
    {
        int width = ir_parse_punctuator_width(cursor);
        if (width == 3) {
            parser->current.text[0] = cursor[0];
            parser->current.text[1] = cursor[1];
            parser->current.text[2] = cursor[2];
            parser->current.text[3] = '\0';
            parser->cursor = cursor + 3;
            return;
        }
        if (width == 2) {
            parser->current.text[0] = cursor[0];
            parser->current.text[1] = cursor[1];
            parser->current.text[2] = '\0';
            parser->cursor = cursor + 2;
            return;
        }
    }

    parser->current.text[0] = *cursor;
    parser->current.text[1] = '\0';
    parser->cursor = cursor + 1;
}

int ir_lookup_value(const IrOptimizerState *state, const char *name, IrInteger *value_out) {
    size_t i;

    if (!state) return -1;

    for (i = state->local_value_count; i > 0; --i) {
        if (ir_text_equals(state->local_values[i - 1U].name, name)) {
            *value_out = state->local_values[i - 1U].integer;
            return 0;
        }
    }
    for (i = state->global_constant_count; i > 0; --i) {
        if (ir_text_equals(state->global_constants[i - 1U].name, name)) {
            *value_out = state->global_constants[i - 1U].integer;
            return 0;
        }
    }

    return -1;
}

static IrIntegerType common_type(IrIntegerType a, IrIntegerType b) {
    /* signed long represents every unsigned int on LP64. */
    return a > b ? a : b;
}

static long long convert(unsigned long long bits, IrIntegerType type) {
    if (type == IR_INT) return (int)bits;
    if (type == IR_UINT) return (unsigned int)bits;
    return (long long)bits;
}

IrInteger ir_integer_cast(IrInteger value, IrIntegerType type) {
    value.type = type;
    value.value = convert((unsigned long long)value.value, type);
    return value;
}

int ir_apply_binary_op(const char *op, IrInteger left, IrInteger right, IrInteger *out) {
    int shift = ir_text_equals(op, "<<") || ir_text_equals(op, ">>");
    IrIntegerType type = shift ? left.type : common_type(left.type, right.type);
    int uns = type == IR_UINT || type == IR_ULONG;
    long long lhs = convert((unsigned long long)left.value, type);
    long long rhs = shift ? right.value : convert((unsigned long long)right.value, type);
    unsigned long long a = (unsigned long long)lhs, b = (unsigned long long)rhs;
    unsigned long long bits;
    long long limit = type == IR_INT ? INT_MAX : LLONG_MAX;
    if (shift) {
        if (b >= (type == IR_INT || type == IR_UINT ? 32U : 64U)) return -1;
        if (*op == '<') {
            if (!uns && (lhs < 0 || a > ((unsigned long long)limit >> b))) return -1;
            bits = a << b;
        } else bits = uns ? a >> b : (unsigned long long)(lhs >> b);
    } else if (ir_text_equals(op, "+") || ir_text_equals(op, "-")) {
        int add = *op == '+';
        bits = add ? a + b : a - b;
        if (!uns) {
            unsigned long long sign = (unsigned long long)limit + 1U;
            if ((a ^ bits) & (add ? ~(a ^ b) : a ^ b) & sign) return -1;
        }
    } else if (ir_text_equals(op, "*")) {
        if (!uns) {
            unsigned long long x = lhs < 0 ? 0ULL - a : a;
            unsigned long long y = rhs < 0 ? 0ULL - b : b;
            unsigned long long max = (unsigned long long)limit + ((lhs < 0) != (rhs < 0));
            if (y && x > max / y) return -1;
        }
        bits = a * b;
    } else if (ir_text_equals(op, "/") || ir_text_equals(op, "%")) {
        if (!rhs || (!uns && lhs == -limit - 1 && rhs == -1)) return -1;
        if (uns) bits = *op == '/' ? a / b : a % b;
        else bits = (unsigned long long)(*op == '/' ? lhs / rhs : lhs % rhs);
    } else if (ir_text_equals(op, "&")) bits = a & b;
    else if (ir_text_equals(op, "^")) bits = a ^ b;
    else if (ir_text_equals(op, "|")) bits = a | b;
    else {
        int cmp = uns ? (a > b) - (a < b) : (lhs > rhs) - (lhs < rhs);
        type = IR_INT;
        if (ir_text_equals(op, "<")) bits = cmp < 0;
        else if (ir_text_equals(op, ">")) bits = cmp > 0;
        else if (ir_text_equals(op, "<=")) bits = cmp <= 0;
        else if (ir_text_equals(op, ">=")) bits = cmp >= 0;
        else if (ir_text_equals(op, "==")) bits = cmp == 0;
        else if (ir_text_equals(op, "!=")) bits = cmp != 0;
        else if (ir_text_equals(op, "&&")) bits = left.value && right.value;
        else if (ir_text_equals(op, "||")) bits = left.value || right.value;
        else return -1;
    }
    out->type = type;
    out->value = convert(bits, type);
    return 0;
}

static int ir_parse_primary_expr(IrConstParser *parser, IrInteger *value_out) {
    if (parser->current.kind == IR_CONST_TOKEN_NUMBER || parser->current.kind == IR_CONST_TOKEN_CHAR) {
        *value_out = parser->current.integer;
        ir_const_next(parser);
        return 0;
    }
    if (parser->current.kind == IR_CONST_TOKEN_IDENTIFIER) {
        if (ir_lookup_value(parser->state, parser->current.text, value_out) != 0) {
            return -1;
        }
        ir_const_next(parser);
        return 0;
    }
    if (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "(")) {
        ir_const_next(parser);
        if (ir_parse_conditional_expr(parser, value_out) != 0) {
            return -1;
        }
        if (parser->current.kind != IR_CONST_TOKEN_PUNCT || !ir_text_equals(parser->current.text, ")")) {
            return -1;
        }
        ir_const_next(parser);
        return 0;
    }
    return -1;
}

static int ir_parse_unary_expr(IrConstParser *parser, IrInteger *value_out) {
    char op[4];

    if (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
        (ir_text_equals(parser->current.text, "+") ||
         ir_text_equals(parser->current.text, "-") ||
         ir_text_equals(parser->current.text, "!") ||
         ir_text_equals(parser->current.text, "~"))) {
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_unary_expr(parser, value_out) != 0) {
            return -1;
        }
        if (ir_text_equals(op, "-")) {
            IrInteger zero = {0, IR_INT};
            return ir_apply_binary_op("-", zero, *value_out, value_out);
        } else if (ir_text_equals(op, "!")) {
            value_out->type = IR_INT;
            value_out->value = !value_out->value;
        } else if (ir_text_equals(op, "~")) {
            value_out->value = convert(~(unsigned long long)value_out->value, value_out->type);
        }
        return 0;
    }

    return ir_parse_primary_expr(parser, value_out);
}

static int ir_parse_multiplicative_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_unary_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           (ir_text_equals(parser->current.text, "*") ||
            ir_text_equals(parser->current.text, "/") ||
            ir_text_equals(parser->current.text, "%"))) {
        char op[4];
        IrInteger rhs;
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_unary_expr(parser, &rhs) != 0 || ir_apply_binary_op(op, *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_additive_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_multiplicative_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           (ir_text_equals(parser->current.text, "+") || ir_text_equals(parser->current.text, "-"))) {
        char op[4];
        IrInteger rhs;
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_multiplicative_expr(parser, &rhs) != 0 || ir_apply_binary_op(op, *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_shift_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_additive_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           (ir_text_equals(parser->current.text, "<<") || ir_text_equals(parser->current.text, ">>"))) {
        char op[4];
        IrInteger rhs;
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_additive_expr(parser, &rhs) != 0 || ir_apply_binary_op(op, *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_relational_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_shift_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           (ir_text_equals(parser->current.text, "<") ||
            ir_text_equals(parser->current.text, ">") ||
            ir_text_equals(parser->current.text, "<=") ||
            ir_text_equals(parser->current.text, ">="))) {
        char op[4];
        IrInteger rhs;
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_shift_expr(parser, &rhs) != 0 || ir_apply_binary_op(op, *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_equality_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_relational_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           (ir_text_equals(parser->current.text, "==") || ir_text_equals(parser->current.text, "!="))) {
        char op[4];
        IrInteger rhs;
        rt_copy_string(op, sizeof(op), parser->current.text);
        ir_const_next(parser);
        if (ir_parse_relational_expr(parser, &rhs) != 0 || ir_apply_binary_op(op, *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_bitand_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_equality_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "&")) {
        IrInteger rhs;
        ir_const_next(parser);
        if (ir_parse_equality_expr(parser, &rhs) != 0 || ir_apply_binary_op("&", *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_bitxor_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_bitand_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "^")) {
        IrInteger rhs;
        ir_const_next(parser);
        if (ir_parse_bitand_expr(parser, &rhs) != 0 || ir_apply_binary_op("^", *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_bitor_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_bitxor_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT &&
           ir_text_equals(parser->current.text, "|") &&
           !ir_text_equals(parser->current.text, "||")) {
        IrInteger rhs;
        ir_const_next(parser);
        if (ir_parse_bitxor_expr(parser, &rhs) != 0 || ir_apply_binary_op("|", *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_logical_and_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_bitor_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "&&")) {
        IrInteger rhs;
        ir_const_next(parser);
        if (ir_parse_bitor_expr(parser, &rhs) != 0 || ir_apply_binary_op("&&", *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ir_parse_logical_or_expr(IrConstParser *parser, IrInteger *value_out) {
    if (ir_parse_logical_and_expr(parser, value_out) != 0) {
        return -1;
    }

    while (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "||")) {
        IrInteger rhs;
        ir_const_next(parser);
        if (ir_parse_logical_and_expr(parser, &rhs) != 0 || ir_apply_binary_op("||", *value_out, rhs, value_out) != 0) {
            return -1;
        }
    }

    return 0;
}

IrInteger ir_select_integer(long long condition, IrInteger yes, IrInteger no) {
    IrInteger result;
    result.type = common_type(yes.type, no.type);
    result.value = convert(condition ? yes.value : no.value, result.type);
    return result;
}

static int ir_parse_conditional_expr(IrConstParser *parser, IrInteger *value_out) {
    IrInteger true_value, false_value;

    if (ir_parse_logical_or_expr(parser, value_out) != 0) {
        return -1;
    }

    if (parser->current.kind == IR_CONST_TOKEN_PUNCT && ir_text_equals(parser->current.text, "?")) {
        ir_const_next(parser);
        if (ir_parse_conditional_expr(parser, &true_value) != 0) {
            return -1;
        }
        if (parser->current.kind != IR_CONST_TOKEN_PUNCT || !ir_text_equals(parser->current.text, ":")) {
            return -1;
        }
        ir_const_next(parser);
        if (ir_parse_conditional_expr(parser, &false_value) != 0) {
            return -1;
        }
        *value_out = ir_select_integer(value_out->value, true_value, false_value);
    }

    return 0;
}

static int evaluate(const char *expr, const IrOperand *first, const IrOptimizerState *state, IrInteger *value_out) {
    IrConstParser parser;

    parser.cursor = expr != 0 ? expr : "";
    parser.operand = first;
    parser.state = state;
    ir_const_next(&parser);

    if (parser.current.kind == IR_CONST_TOKEN_EOF ||
        parser.current.kind == IR_CONST_TOKEN_INVALID ||
        ir_parse_conditional_expr(&parser, value_out) != 0) {
        return -1;
    }

    return parser.current.kind == IR_CONST_TOKEN_EOF ? 0 : -1;
}

int ir_evaluate_integer(const char *expr, const IrOptimizerState *state, IrInteger *value_out) {
    return evaluate(expr, 0, state, value_out);
}

int ir_evaluate_operands(const IrOperand *first, const IrOptimizerState *state, IrInteger *value_out) {
    return evaluate(0, first, state, value_out);
}

int ir_evaluate_constant_expression(const char *expr, const IrOptimizerState *state, long long *value_out) {
    IrInteger integer;
    if (ir_evaluate_integer(expr, state, &integer)) return -1;
    *value_out = integer.value;
    return 0;
}
