/* Expression tokenization and syntax classification helpers. */

#include "backend_internal.h"
#include "ir_internal.h"

static int expr_read_punctuator_width(const char *cursor) {
    if ((cursor[0] == '<' && cursor[1] == '<' && cursor[2] == '=') ||
        (cursor[0] == '>' && cursor[1] == '>' && cursor[2] == '=')) {
        return 3;
    }
    if (cursor[0] == '&' && cursor[1] == '&') {
        return 2;
    }
    if (cursor[0] == '|' && cursor[1] == '|') {
        return 2;
    }
    if (cursor[0] == '=' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '!' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '<' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '>' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '<' && cursor[1] == '<') {
        return 2;
    }
    if (cursor[0] == '>' && cursor[1] == '>') {
        return 2;
    }
    if (cursor[0] == '&' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '|' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '^' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '+' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '-' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '*' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '/' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '%' && cursor[1] == '=') {
        return 2;
    }
    if (cursor[0] == '+' && cursor[1] == '+') {
        return 2;
    }
    if (cursor[0] == '-' && cursor[1] == '-') {
        return 2;
    }
    if (cursor[0] == '-' && cursor[1] == '>') {
        return 2;
    }
    return 0;
}

/* This buffer is private to the single decoding pass. Expression cursors
   copy only a small operand descriptor, never a full IR line. */
typedef struct {
    const char *cursor;
    struct {
        ExprTokenKind kind;
        char text[COMPILER_IR_LINE_CAPACITY];
        size_t text_length;
        long long number_value;
        int number_is_unsigned;
        int number_is_floating;
    } current;
    IrScalar scalar;
} OperandLexer;

static void lex_operand(OperandLexer *parser) {
    const char *cursor = skip_spaces(parser->cursor);
    size_t length = 0;

    parser->cursor = cursor;
    parser->current.text[0] = '\0';
    parser->current.number_value = 0;
    parser->current.number_is_unsigned = 0;
    parser->current.number_is_floating = 0;
    parser->current.text_length = 0U;
    parser->scalar = IR_UNKNOWN;

    if (*cursor == '\0') {
        parser->current.kind = EXPR_TOKEN_EOF;
        return;
    }

    if ((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') || *cursor == '_') {
        parser->current.kind = EXPR_TOKEN_IDENTIFIER;
        while (((*cursor >= 'a' && *cursor <= 'z') ||
                (*cursor >= 'A' && *cursor <= 'Z') ||
                (*cursor >= '0' && *cursor <= '9') ||
                *cursor == '_') &&
               length + 1 < sizeof(parser->current.text)) {
            parser->current.text[length++] = *cursor++;
        }
        parser->current.text[length] = '\0';
        parser->cursor = cursor;
        return;
    }

    if (*cursor >= '0' && *cursor <= '9') {
        parser->current.kind = EXPR_TOKEN_NUMBER;
        if (*cursor == '0' && (cursor[1] == 'x' || cursor[1] == 'X')) {
            if (length + 2 < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
                parser->current.text[length++] = *cursor++;
            } else {
                cursor += 2;
            }
            while (((*cursor >= '0' && *cursor <= '9') ||
                    (*cursor >= 'a' && *cursor <= 'f') ||
                    (*cursor >= 'A' && *cursor <= 'F')) &&
                   length + 1 < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
            }
            if (*cursor == '.') {
                parser->current.number_is_floating = 1;
                if (length + 1 < sizeof(parser->current.text)) parser->current.text[length++] = *cursor++;
                while (((*cursor >= '0' && *cursor <= '9') ||
                        (*cursor >= 'a' && *cursor <= 'f') ||
                        (*cursor >= 'A' && *cursor <= 'F')) && length + 1 < sizeof(parser->current.text))
                    parser->current.text[length++] = *cursor++;
            }
            if (*cursor == 'p' || *cursor == 'P') {
                parser->current.number_is_floating = 1;
                if (length + 1 < sizeof(parser->current.text)) parser->current.text[length++] = *cursor++;
                if ((*cursor == '+' || *cursor == '-') && length + 1 < sizeof(parser->current.text))
                    parser->current.text[length++] = *cursor++;
                while (*cursor >= '0' && *cursor <= '9' && length + 1 < sizeof(parser->current.text))
                    parser->current.text[length++] = *cursor++;
            }
        } else {
            while (*cursor >= '0' && *cursor <= '9' && length + 1 < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor++;
            }
            if (*cursor == '.') {
                parser->current.number_is_floating = 1;
                if (length + 1 < sizeof(parser->current.text)) {
                    parser->current.text[length++] = *cursor;
                }
                cursor += 1;
                while (*cursor >= '0' && *cursor <= '9') {
                    if (length + 1 < sizeof(parser->current.text)) {
                        parser->current.text[length++] = *cursor;
                    }
                    cursor += 1;
                }
            }
            if (*cursor == 'e' || *cursor == 'E') {
                parser->current.number_is_floating = 1;
                if (length + 1 < sizeof(parser->current.text)) {
                    parser->current.text[length++] = *cursor;
                }
                cursor += 1;
                if (*cursor == '+' || *cursor == '-') {
                    if (length + 1 < sizeof(parser->current.text)) {
                        parser->current.text[length++] = *cursor;
                    }
                    cursor += 1;
                }
                while (*cursor >= '0' && *cursor <= '9') {
                    if (length + 1 < sizeof(parser->current.text)) {
                        parser->current.text[length++] = *cursor;
                    }
                    cursor += 1;
                }
            }
        }
        parser->current.text[length] = '\0';
        while (*cursor == 'u' || *cursor == 'U' || *cursor == 'l' || *cursor == 'L' ||
               *cursor == 'f' || *cursor == 'F') {
            if (*cursor == 'u' || *cursor == 'U') {
                parser->current.number_is_unsigned = 1;
            }
            if (*cursor == 'f' || *cursor == 'F') {
                parser->current.number_is_floating = 1;
            }
            if (length + 1 < sizeof(parser->current.text)) {
                parser->current.text[length++] = *cursor;
                parser->current.text[length] = '\0';
            }
            cursor += 1;
        }
        if (!parser->current.number_is_floating) {
            IrConstParser literal;
            literal.operand = 0;
            literal.cursor = parser->current.text;
            literal.state = 0;
            ir_const_next(&literal);
            if (literal.current.kind != IR_CONST_TOKEN_NUMBER || *literal.cursor) {
                parser->current.kind = EXPR_TOKEN_INVALID;
            } else {
                IrInteger integer = literal.current.integer;
                parser->current.number_value = integer.value;
                parser->current.number_is_unsigned = integer.type == IR_UINT || integer.type == IR_ULONG;
                parser->scalar = integer.type == IR_INT ? IR_I32 : integer.type == IR_UINT ? IR_U32 :
                                 integer.type == IR_LONG ? IR_I64 : IR_U64;
            }
        } else parser->scalar = IR_F64;
        parser->cursor = cursor;
        return;
    }

    if (*cursor == '\'') {
        char ch = 0;
        parser->current.kind = EXPR_TOKEN_CHAR;
        parser->scalar = IR_I32;
        cursor += 1;
        if (*cursor == '\\' && cursor[1] != '\0') {
            cursor += 1;
            ch = backend_decode_escaped_char(&cursor);
        } else {
            ch = *cursor;
            if (*cursor != '\0') {
                cursor += 1;
            }
        }
        parser->current.number_value = (long long)(unsigned char)ch;
        while (*cursor != '\0' && *cursor != '\'') {
            cursor += 1;
        }
        if (*cursor == '\'') {
            cursor += 1;
        }
        parser->cursor = cursor;
        return;
    }

    if (*cursor == '"') {
        parser->current.kind = EXPR_TOKEN_STRING;
        parser->scalar = IR_POINTER;
        do {
            cursor += 1;
            while (*cursor != '\0' && *cursor != '"' && length + 1 < sizeof(parser->current.text)) {
                if (*cursor == '\\' && cursor[1] != '\0') {
                    cursor += 1;
                    parser->current.text[length++] = backend_decode_escaped_char(&cursor);
                    continue;
                }
                parser->current.text[length++] = *cursor++;
            }
            if (*cursor == '"') {
                cursor += 1;
            }
            cursor = skip_spaces(cursor);
        } while (*cursor == '"');
        parser->current.text[length] = '\0';
        parser->current.text_length = length;
        parser->cursor = cursor;
        return;
    }

    parser->current.kind = EXPR_TOKEN_PUNCT;
    {
        int punctuator_width = expr_read_punctuator_width(cursor);
        if (punctuator_width == 3) {
            parser->current.text[0] = cursor[0];
            parser->current.text[1] = cursor[1];
            parser->current.text[2] = cursor[2];
            parser->current.text[3] = '\0';
            parser->cursor = cursor + 3;
            return;
        }
        if (punctuator_width == 2) {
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

static const char *literal_type(IrScalar scalar) {
    if (scalar == IR_I32) return "int";
    if (scalar == IR_U32) return "unsigned int";
    if (scalar == IR_I64) return "long";
    if (scalar == IR_U64) return "unsigned long";
    if (scalar == IR_F64) return "double";
    if (scalar == IR_POINTER) return "char*";
    return 0;
}

IrOperand *ir_expression_operands(RtArena *arena, const char *expr) {
    OperandLexer lexer;
    IrOperand *first = 0, *last = 0, *open = 0;
    lexer.cursor = expr;
    for (;;) {
        lex_operand(&lexer);
        size_t len = lexer.current.kind == EXPR_TOKEN_STRING ? lexer.current.text_length : rt_strlen(lexer.current.text);
        IrOperand *item = rt_arena_alloc(arena, sizeof(*item) + len + 1);
        if (!item) return 0;
        char *text = (char *)(item + 1);
        memcpy(text, lexer.current.text, len + 1);
        item->token.text = text;
        item->token.text_length = lexer.current.text_length;
        item->token.kind = lexer.current.kind;
        item->token.number_value = lexer.current.number_value;
        item->token.number_is_unsigned = lexer.current.number_is_unsigned;
        item->token.number_is_floating = lexer.current.number_is_floating;
        item->end = lexer.cursor;
        item->scalar = lexer.scalar;
        item->type = literal_type(item->scalar);
        item->declaration = 0;
        item->next_call = 0;
        item->precedence = 0;
        item->match = item->next = 0;
        if (lexer.current.kind == EXPR_TOKEN_PUNCT) {
            item->precedence = ir_value_precedence(text);
            if (*text == '(' || *text == '[' || *text == '{') {
                item->match = open;
                open = item;
            } else if (open && ((*text == ')' && *open->token.text == '(') ||
                                (*text == ']' && *open->token.text == '[') ||
                                (*text == '}' && *open->token.text == '{'))) {
                IrOperand *parent = open->match;
                item->match = open;
                open->match = item;
                open = parent;
            }
        }
        if (last) last->next = item;
        else first = item;
        last = item;
        if (item->token.kind == EXPR_TOKEN_EOF) break;
    }
    while (open) {
        IrOperand *parent = open->match;
        open->match = 0;
        open = parent;
    }
    return first;
}

static void select_operand(ExprParser *parser, IrOperand *operand) {
    if (operand == parser->stop) {
        parser->operand = 0;
        rt_memset(&parser->current, 0, sizeof(parser->current));
        parser->current.text = "";
        return;
    }
    parser->operand = operand;
    parser->cursor = operand->end;
    parser->current = operand->token;
}

void expr_begin_range(ExprParser *parser, BackendState *state, IrRange range) {
    parser->state = state;
    parser->stop = range.stop;
    parser->cursor = range.first ? range.first->end : "";
    select_operand(parser, range.first);
}

void expr_begin(ExprParser *parser, BackendState *state, const char *expr) {
    parser->state = state;
    parser->stop = 0;
    const CompilerIr *ir = state->ir;
    IrOperand *first = 0;
    if (ir->instructions && state->current_ir_index >= 0 && (size_t)state->current_ir_index < ir->count) {
        const IrInstruction *op = &ir->instructions[state->current_ir_index];
        if (op->operands && (expr == op->expression || names_equal(expr, op->expression))) first = op->operands;
    }
    if (!first) first = ir_expression_operands(state->literals, expr);
    if (!first) {
        backend_set_error(state->backend, "out of memory decoding expression operands");
        parser->operand = 0;
        parser->cursor = expr;
        rt_memset(&parser->current, 0, sizeof(parser->current));
        parser->current.text = "";
        parser->current.kind = EXPR_TOKEN_INVALID;
        return;
    }
    select_operand(parser, first);
}

void expr_next(ExprParser *parser) {
    if (parser->operand && parser->operand->next) select_operand(parser, parser->operand->next);
    else if (parser->current.kind == EXPR_TOKEN_INVALID) parser->current.kind = EXPR_TOKEN_EOF;
}

int expr_skip_group(ExprParser *parser) {
    IrOperand *item = parser->operand;
    if (!item || !item->match || !item->match->next || item->match->end < item->end) return 0;
    select_operand(parser, item->match->next);
    return 1;
}

int expr_match_punct(ExprParser *parser, const char *text) {
    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, text)) {
        expr_next(parser);
        return 1;
    }
    return 0;
}

int expr_expect_punct(ExprParser *parser, const char *text) {
    if (!expr_match_punct(parser, text)) {
        char message[96];

        rt_copy_string(message, sizeof(message), "expected `");
        rt_copy_string(message + rt_strlen(message), sizeof(message) - rt_strlen(message), text);
        rt_copy_string(message + rt_strlen(message), sizeof(message) - rt_strlen(message), "` in backend");
        backend_set_error_with_line(parser->state->backend, message, parser->current.text);
        return -1;
    }
    return 0;
}

int expr_is_assignment_operator_text(const char *text) {
    if (names_equal(text, "=")) {
        return 1;
    }
    if (names_equal(text, "&=")) {
        return 1;
    }
    if (names_equal(text, "|=")) {
        return 1;
    }
    if (names_equal(text, "^=")) {
        return 1;
    }
    if (names_equal(text, "<<=")) {
        return 1;
    }
    if (names_equal(text, ">>=")) {
        return 1;
    }
    if (names_equal(text, "+=")) {
        return 1;
    }
    if (names_equal(text, "-=")) {
        return 1;
    }
    if (names_equal(text, "*=")) {
        return 1;
    }
    if (names_equal(text, "/=")) {
        return 1;
    }
    if (names_equal(text, "%=")) {
        return 1;
    }
    return 0;
}

int expr_is_assignment_stop_text(const char *text) {
    if (names_equal(text, ",")) {
        return 1;
    }
    if (names_equal(text, ":")) {
        return 1;
    }
    if (names_equal(text, "?")) {
        return 1;
    }
    return 0;
}

const char *expr_binary_op_for_assignment(const char *op) {
    if (names_equal(op, "+=")) {
        return "+";
    }
    if (names_equal(op, "&=")) {
        return "&";
    }
    if (names_equal(op, "|=")) {
        return "|";
    }
    if (names_equal(op, "^=")) {
        return "^";
    }
    if (names_equal(op, "<<=")) {
        return "<<";
    }
    if (names_equal(op, ">>=")) {
        return ">>";
    }
    if (names_equal(op, "-=")) {
        return "-";
    }
    if (names_equal(op, "*=")) {
        return "*";
    }
    if (names_equal(op, "/=")) {
        return "/";
    }
    return "%";
}

int expr_is_incdec_text(const char *text) {
    return names_equal(text, "++") || names_equal(text, "--");
}

int expr_is_index_or_arrow_text(const char *text) {
    return names_equal(text, "[") || names_equal(text, "->");
}

int expr_is_unary_prefix_text(const char *text) {
    if (expr_is_incdec_text(text)) {
        return 1;
    }
    if (names_equal(text, "-")) {
        return 1;
    }
    if (names_equal(text, "!")) {
        return 1;
    }
    if (names_equal(text, "~")) {
        return 1;
    }
    if (names_equal(text, "&")) {
        return 1;
    }
    if (names_equal(text, "*")) {
        return 1;
    }
    if (names_equal(text, "+")) {
        return 1;
    }
    return 0;
}
