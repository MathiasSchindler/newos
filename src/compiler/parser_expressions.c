/* Runtime expression and initializer parsing helpers. */

#include "parser_internal.h"
#include "ir_internal.h"

/* Forward declarations for mutually-recursive static helpers. */
static int parse_multiplicative_expression(CompilerParser *parser);
static int parse_additive_expression(CompilerParser *parser);
static int parse_shift_expression(CompilerParser *parser);
static int parse_relational_expression(CompilerParser *parser);
static int parse_equality_expression(CompilerParser *parser);
static int parse_bitand_expression(CompilerParser *parser);
static int parse_bitxor_expression(CompilerParser *parser);
static int parse_bitor_expression(CompilerParser *parser);
static int parse_logical_and_expression(CompilerParser *parser);
static int parse_logical_or_expression(CompilerParser *parser);

static int skip_braced_initializer(CompilerParser *parser) {
    size_t depth = 0U;

    if (parser == 0 || !current_is_punct(parser, "{")) {
        return -1;
    }

    for (;;) {
        if (parser->current.kind == COMPILER_TOKEN_EOF) {
            set_error(parser, "expected } in initializer");
            return -1;
        }
        if (current_is_punct(parser, "{")) {
            depth += 1U;
            if (depth > COMPILER_MAX_INITIALIZER_DEPTH) {
                set_error(parser, "initializer nesting too deep");
                return -1;
            }
        } else if (current_is_punct(parser, "}")) {
            if (depth == 0U) {
                set_error(parser, "expected } in initializer");
                return -1;
            }
            depth -= 1U;
            if (advance(parser) != 0) {
                return -1;
            }
            if (depth == 0U) {
                return 0;
            }
            continue;
        }
        if (advance(parser) != 0) {
            return -1;
        }
    }
}

int parse_initializer(CompilerParser *parser) {
    int result = 0;

    if (parser == 0) {
        return -1;
    }
    if (parser->initializer_depth >= COMPILER_MAX_INITIALIZER_DEPTH) {
        set_error(parser, "initializer nesting too deep");
        return -1;
    }
    parser->initializer_depth += 1U;

    if (current_is_punct(parser, "{")) {
        result = skip_braced_initializer(parser);
        goto done;
    }

    result = parse_assignment_expression(parser);

done:
    parser->initializer_depth -= 1U;
    return result;
}

static int parse_primary_expression(CompilerParser *parser) {
    if (current_is_identifier(parser) ||
        parser->current.kind == COMPILER_TOKEN_NUMBER ||
        parser->current.kind == COMPILER_TOKEN_CHAR ||
        parser->current.kind == COMPILER_TOKEN_STRING) {
        CompilerTokenKind kind = parser->current.kind;
        CompilerToken next;
        char name[COMPILER_TYPEDEF_NAME_CAPACITY];
        int as_call = 0;

        if (kind == COMPILER_TOKEN_NUMBER) {
            char text[COMPILER_IR_NAME_CAPACITY];
            IrInteger value;
            copy_token_text(&parser->current, text, sizeof(text));
            int hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
            int floating = 0;
            for (size_t i = 0; text[i]; ++i)
                if (text[i] == '.' || (hex ? text[i] == 'p' || text[i] == 'P' : text[i] == 'e' || text[i] == 'E'))
                    floating = 1;
            if (!floating && (parser->current.length >= sizeof(text) || ir_evaluate_integer(text, 0, &value))) {
                set_error(parser, "invalid integer literal");
                return -1;
            }
        }
        parser->expression_lvalue = kind == COMPILER_TOKEN_IDENTIFIER;
        if (kind == COMPILER_TOKEN_IDENTIFIER) {
            copy_token_text(&parser->current, name, sizeof(name));
            if (peek_token(parser, &next) == 0 && next.kind == COMPILER_TOKEN_PUNCTUATOR && token_text_equals(&next, "(")) {
                as_call = 1;
            }
            if (compiler_semantic_use_identifier(&parser->semantic, name, as_call) != 0) {
                return semantic_error(parser);
            }
        }

        if (advance(parser) != 0) {
            return -1;
        }

        while (kind == COMPILER_TOKEN_STRING && parser->current.kind == COMPILER_TOKEN_STRING) {
            if (advance(parser) != 0) {
                return -1;
            }
        }

        return 0;
    }

    if (current_is_punct(parser, "(") && looks_like_compound_literal_after_lparen(parser)) {
        if (advance(parser) != 0 || parse_type_name(parser) != 0 || expect_punct(parser, ")") != 0) {
            return -1;
        }
        if (parse_initializer(parser)) return -1;
        parser->expression_lvalue = 1;
        return 0;
    }

    if (current_is_punct(parser, "(")) {
        if (advance(parser) != 0 || parse_expression(parser) != 0 || expect_punct(parser, ")") != 0) {
            return -1;
        }
        return 0;
    }

    set_error(parser, "expected primary expression");
    return -1;
}

static int parse_postfix_expression(CompilerParser *parser) {
    const char *signature = 0;
    if (current_is_identifier(parser)) {
        CompilerType type;
        char name[COMPILER_TYPEDEF_NAME_CAPACITY];
        copy_token_text(&parser->current, name, sizeof(name));
        if (!compiler_semantic_lookup_symbol_type(&parser->semantic, name, &type))
            signature = type.signature;
    }
    if (parse_primary_expression(parser) != 0) {
        return -1;
    }

    while (current_is_punct(parser, "[") ||
           current_is_punct(parser, "(") ||
           current_is_punct(parser, ".") ||
           current_is_punct(parser, "->") ||
           current_is_punct(parser, "++") ||
           current_is_punct(parser, "--")) {
        if (current_is_punct(parser, "[")) {
            if (advance(parser) != 0) {
                return -1;
            }
            if (!current_is_punct(parser, "]") && parse_expression(parser) != 0) {
                return -1;
            }
            if (expect_punct(parser, "]") != 0) {
                return -1;
            }
            parser->expression_lvalue = 1;
            signature = 0;
            continue;
        }

        if (current_is_punct(parser, "(")) {
            size_t count = 0;
            if (advance(parser) != 0) {
                return -1;
            }
            if (!current_is_punct(parser, ")")) {
                for (;;) {
                    if (parse_assignment_expression(parser) != 0) {
                        return -1;
                    }
                    ++count;
                    if (!current_is_punct(parser, ",")) {
                        break;
                    }
                    if (advance(parser) != 0) {
                        return -1;
                    }
                }
            }
            if (signature) {
                size_t n = rt_strlen(signature);
                int variadic = n && signature[n - 1] == '.';
                if (variadic ? count < n - 1 : count != n) {
                    set_error(parser, "wrong number of arguments to function");
                    return -1;
                }
            }
            signature = 0;
            parser->expression_lvalue = 0;
            if (expect_punct(parser, ")") != 0) {
                return -1;
            }
            continue;
        }

        if (current_is_punct(parser, ".") || current_is_punct(parser, "->")) {
            signature = 0;
            parser->expression_lvalue = 1;
            if (advance(parser) != 0 || expect_identifier(parser, 0, 0, 0) != 0) {
                return -1;
            }
            continue;
        }

        if (!parser->expression_lvalue) {
            set_error(parser, "increment requires a modifiable lvalue");
            return -1;
        }
        parser->expression_lvalue = 0;
        if (advance(parser) != 0) {
            return -1;
        }
    }

    return 0;
}

static int parse_cast_expression(CompilerParser *parser);

static int parse_unary_expression(CompilerParser *parser) {
    if (current_is_punct(parser, "++") ||
        current_is_punct(parser, "--") ||
        current_is_punct(parser, "&") ||
        current_is_punct(parser, "*") ||
        current_is_punct(parser, "+") ||
        current_is_punct(parser, "-") ||
        current_is_punct(parser, "!") ||
        current_is_punct(parser, "~")) {
        int deref = current_is_punct(parser, "*");
        int update = current_is_punct(parser, "++") || current_is_punct(parser, "--");
        if (advance(parser) != 0) {
            return -1;
        }
        if (deref && current_is_identifier(parser)) {
            CompilerType type;
            CompilerToken next;
            char name[COMPILER_TYPEDEF_NAME_CAPACITY];
            copy_token_text(&parser->current, name, sizeof(name));
            if (!compiler_semantic_lookup_symbol_type(&parser->semantic, name, &type) &&
                !type.pointer_depth && !type.is_array && !type.is_function &&
                type.base != COMPILER_BASE_UNKNOWN && !peek_token(parser, &next) &&
                !token_text_equals(&next, ".") && !token_text_equals(&next, "->") &&
                !token_text_equals(&next, "[") && !token_text_equals(&next, "(")) {
                set_error(parser, "dereference requires a pointer");
                return -1;
            }
        }
        if (parse_cast_expression(parser)) return -1;
        if (update && !parser->expression_lvalue) {
            set_error(parser, "increment requires a modifiable lvalue");
            return -1;
        }
        parser->expression_lvalue = deref;
        return 0;
    }

    if (current_is_keyword(parser, "sizeof")) {
        if (advance(parser) != 0) {
            return -1;
        }
        if (current_is_punct(parser, "(") && looks_like_type_name_after_lparen(parser)) {
            if (advance(parser) != 0 || parse_type_name(parser) != 0 || expect_punct(parser, ")") != 0) {
                return -1;
            }
            parser->expression_lvalue = 0;
            return 0;
        }
        if (parse_cast_expression(parser)) return -1;
        parser->expression_lvalue = 0;
        return 0;
    }

    return parse_postfix_expression(parser);
}

static int parse_cast_expression(CompilerParser *parser) {
    if (current_is_punct(parser, "(") &&
        looks_like_type_name_after_lparen(parser) &&
        !looks_like_compound_literal_after_lparen(parser)) {
        if (advance(parser) != 0 || parse_type_name(parser) != 0 || expect_punct(parser, ")") != 0) {
            return -1;
        }
        if (parse_cast_expression(parser)) return -1;
        parser->expression_lvalue = 0;
        return 0;
    }

    return parse_unary_expression(parser);
}

static int parse_level_operand(CompilerParser *parser, int level) {
    switch (level) {
        case 0: return parse_cast_expression(parser);
        case 1: return parse_multiplicative_expression(parser);
        case 2: return parse_additive_expression(parser);
        case 3: return parse_shift_expression(parser);
        case 4: return parse_relational_expression(parser);
        case 5: return parse_equality_expression(parser);
        case 6: return parse_bitand_expression(parser);
        case 7: return parse_bitxor_expression(parser);
        case 8: return parse_bitor_expression(parser);
        default: return parse_logical_and_expression(parser);
    }
}

static int current_matches_binary_level(const CompilerParser *parser, int level) {
    switch (level) {
        case 0:
            return current_is_punct(parser, "*") || current_is_punct(parser, "/") || current_is_punct(parser, "%");
        case 1:
            return current_is_punct(parser, "+") || current_is_punct(parser, "-");
        case 2:
            return current_is_punct(parser, "<<") || current_is_punct(parser, ">>");
        case 3:
            return current_is_punct(parser, "<") || current_is_punct(parser, ">") ||
                   current_is_punct(parser, "<=") || current_is_punct(parser, ">=");
        case 4:
            return current_is_punct(parser, "==") || current_is_punct(parser, "!=");
        case 5:
            return current_is_punct(parser, "&");
        case 6:
            return current_is_punct(parser, "^");
        case 7:
            return current_is_punct(parser, "|");
        case 8:
            return current_is_punct(parser, "&&");
        case 9:
            return current_is_punct(parser, "||");
    }
    return 0;
}

static int parse_binary_chain(CompilerParser *parser, int level) {
    if (parse_level_operand(parser, level) != 0) {
        return -1;
    }

    while (current_matches_binary_level(parser, level)) {
        if (advance(parser) != 0) {
            return -1;
        }
        if (parse_level_operand(parser, level) != 0) {
            return -1;
        }
        parser->expression_lvalue = 0;
    }

    return 0;
}

static int parse_multiplicative_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 0);
}

static int parse_additive_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 1);
}

static int parse_shift_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 2);
}

static int parse_relational_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 3);
}

static int parse_equality_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 4);
}

static int parse_bitand_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 5);
}

static int parse_bitxor_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 6);
}

static int parse_bitor_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 7);
}

static int parse_logical_and_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 8);
}

static int parse_logical_or_expression(CompilerParser *parser) {
    return parse_binary_chain(parser, 9);
}

static int parse_conditional_expression(CompilerParser *parser) {
    if (parse_logical_or_expression(parser) != 0) {
        return -1;
    }

    if (current_is_punct(parser, "?")) {
        if (advance(parser) != 0 ||
            parse_expression(parser) != 0 ||
            expect_punct(parser, ":") != 0 ||
            parse_conditional_expression(parser) != 0) {
            return -1;
        }
        parser->expression_lvalue = 0;
    }

    return 0;
}

int parse_assignment_expression(CompilerParser *parser) {
    if (parse_conditional_expression(parser) != 0) {
        return -1;
    }

    if (current_is_assignment_op(parser)) {
        if (!parser->expression_lvalue) {
            set_error(parser, "assignment requires a modifiable lvalue");
            return -1;
        }
        if (advance(parser) != 0 || parse_assignment_expression(parser) != 0) {
            return -1;
        }
        parser->expression_lvalue = 0;
    }

    return 0;
}

int parse_expression(CompilerParser *parser) {
    if (parse_assignment_expression(parser) != 0) {
        return -1;
    }

    while (current_is_punct(parser, ",")) {
        if (advance(parser) != 0 || parse_assignment_expression(parser) != 0) {
            return -1;
        }
        parser->expression_lvalue = 0;
    }

    return 0;
}
