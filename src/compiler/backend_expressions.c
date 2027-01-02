/* Expression lowering and initializer emission helpers. */

#include "backend_arm64.h"
#include "ir_internal.h"

static int expr_parse_postfix_suffixes(ExprParser *parser, int word_index, int current_is_address, int load_final_address, const char *base_type);
static int emit_binary_op(BackendState *state, const char *op);
static int expr_parse_expression(ExprParser *parser);
static int u128_parse_assignment(ExprParser *parser);
static int u128_parse_comparison(ExprParser *parser, int uns);
static int emit_offset_address(BackendState *state, const char *name, int offset_bytes);
static int emit_initializer_value_at_offset(ExprParser *parser, BackendState *state, const char *name,
                                            int offset_bytes, const char *type_text);
static int zero_initializer(BackendState *state, const char *name, int bytes);
static int expr_parse_lvalue_suffixes(ExprParser *parser,
                                      int *byte_sized,
                                      int word_index,
                                      int current_is_address,
                                      const char *base_type);
static int expr_parse_unary(ExprParser *parser);
static int normalize_assignment_result(BackendState *state, int width);
static int convert_scalar(BackendState *state, const char *source, const char *target);
static int emit_double_binary_op(BackendState *state, const char *op);
static int expr_parse_multiplicative(ExprParser *parser);
static int expr_parse_additive(ExprParser *parser);
static int expr_parse_shift(ExprParser *parser);
static int expr_parse_relational(ExprParser *parser);
static int expr_parse_equality(ExprParser *parser);
static int expr_parse_bitand(ExprParser *parser);
static int expr_parse_bitxor(ExprParser *parser);
static int expr_parse_bitor(ExprParser *parser);
static int emit_cleanup_call_arguments(BackendState *state, int arg_count);
static int emit_indirect_postfix_call(ExprParser *parser, int current_is_address, int byte_sized);

static int type_is_double_scalar(const char *type_text) {
    return type_text != 0 && text_contains(type_text, "double") &&
           !text_contains(type_text, "*") && !text_contains(type_text, "[");
}

static int sizeof_token_is_type_specifier(const char *text) {
    return names_equal(text, "void") ||
           names_equal(text, "char") ||
           names_equal(text, "short") ||
           names_equal(text, "int") ||
           names_equal(text, "long") ||
           names_equal(text, "signed") ||
           names_equal(text, "unsigned") ||
           names_equal(text, "__int128") ||
           names_equal(text, "struct") ||
           names_equal(text, "union") ||
           names_equal(text, "enum");
}

static void append_sizeof_type_token(char *buffer, size_t buffer_size, const char *separator, const char *token) {
    size_t length;

    if (buffer_size == 0 || token == 0 || token[0] == '\0') {
        return;
    }
    length = rt_strlen(buffer);
    if (separator != 0 && separator[0] != '\0' && length + 1U < buffer_size) {
        rt_copy_string(buffer + length, buffer_size - length, separator);
        length = rt_strlen(buffer);
    }
    if (length < buffer_size) {
        rt_copy_string(buffer + length, buffer_size - length, token);
    }
}

static int update_step(BackendState *state, const char *type) {
    if (type && (type_is_pointer_like(type) || text_contains(type, "[")))
        return array_index_scale(state, type, 1);
    return 1;
}

static int emit_update(BackendState *state, const char *type, const char *op) {
    if (type_is_double_scalar(type)) {
        if (emit_load_immediate(state, 0x3ff0000000000000LL)) return -1;
        return emit_double_binary_op(state, op);
    }
    if (emit_load_immediate(state, update_step(state, type)) || emit_binary_op(state, op)) return -1;
    return names_equal(type, "_Bool") ? convert_scalar(state, "int", type) : 0;
}

static int emit_identifier_incdec(BackendState *state, const char *name, int delta, int return_old) {
    const char *result_register = backend_is_aarch64(state) ? "x0" : "%rax";
    const char *op = delta > 0 ? "+" : "-";
    int local_index = find_local(state, name);
    const char *type = lookup_name_type_text(state, name);
    int step = update_step(state, type);

    if (backend_is_aarch64(state) && local_index >= 0 && state->locals[local_index].pointer_depth &&
        state->locals[local_index].cached_register >= 0 && step > 0 && step <= 4095) {
        int reg = arm_register(arm_cached_reg(state, state->locals[local_index].cached_register));
        if (return_old && arm_regs(state, A64_MOV, 1, 0, reg, 0, 0)) return -1;
        if (arm_immediate(state, delta > 0 ? A64_ADD : A64_SUB, 1, reg, reg, step)) return -1;
        return return_old ? 0 : arm_regs(state, A64_MOV, 1, 0, reg, 0, 0);
    }
    if (!backend_is_aarch64(state) && local_index >= 0 && state->locals[local_index].cached_register >= 0 &&
        !names_equal(type, "_Bool") && !type_is_double_scalar(type)) {
        char line[64];
        const char *reg = backend_x86_cached_register_name(state->locals[local_index].cached_register);

        if (reg == 0) {
            return -1;
        }
        if (return_old && emit_load_name(state, name) != 0) {
            return -1;
        }
        rt_copy_string(line, sizeof(line), delta > 0 ? "addq $" : "subq $");
        rt_unsigned_to_string((unsigned int)step, line + 6, sizeof(line) - 6);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", ");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
        return return_old ? 0 : emit_load_name(state, name);
    }

    if (emit_load_name(state, name) != 0) {
        return -1;
    }
    if (return_old && emit_push_value(state) != 0) {
        return -1;
    }
    if (emit_push_value(state) != 0) {
        return -1;
    }
    if (emit_update(state, type, op)) return -1;
    if (normalize_assignment_result(state, type_access_size(type, 1)) || emit_store_name(state, name)) {
        return -1;
    }
    if (return_old) {
        return emit_pop_to_register(state, result_register);
    }
    return 0;
}

static int emit_address_incdec(BackendState *state, const char *type, int byte_sized, int delta, int return_old) {
    const char *result_register = backend_is_aarch64(state) ? "x0" : "%rax";
    const char *op = delta > 0 ? "+" : "-";

    if (emit_push_value(state) != 0) {
        return -1;
    }
    if (emit_load_from_address_register(state, result_register, byte_sized) != 0) {
        return -1;
    }
    if (return_old) {
        if (backend_is_aarch64(state)) {
            if (arm_regs(state, A64_MOV, 1, 11, 0, 0, 0)) {
                return -1;
            }
        } else if (emit_instruction(state, "movq %rax, %r11") != 0) {
            return -1;
        }
    }
    if (emit_push_value(state) != 0) {
        return -1;
    }
    if (emit_update(state, type, op)) return -1;
    if (normalize_assignment_result(state, byte_sized) || emit_pop_address_and_store(state, byte_sized)) {
        return -1;
    }
    if (return_old) {
        return backend_is_aarch64(state) ? arm_regs(state, A64_MOV, 1, 0, 11, 0, 0)
                                         : emit_instruction(state, "movq %r11, %rax");
    }
    return 0;
}

static int expr_group_has_postfix_incdec(ExprParser *parser) {
    ExprParser snapshot = *parser;
    int depth = 0;

    while (snapshot.current.kind != EXPR_TOKEN_EOF) {
        if (snapshot.current.kind == EXPR_TOKEN_PUNCT && names_equal(snapshot.current.text, "(")) {
            depth += 1;
        } else if (snapshot.current.kind == EXPR_TOKEN_PUNCT && names_equal(snapshot.current.text, ")")) {
            if (depth == 0) {
                expr_next(&snapshot);
                return snapshot.current.kind == EXPR_TOKEN_PUNCT &&
                       (names_equal(snapshot.current.text, "++") || names_equal(snapshot.current.text, "--"));
            }
            depth -= 1;
        }
        expr_next(&snapshot);
    }
    return 0;
}

static int emit_member_offset(BackendState *state, int offset) {
    if (offset <= 0) return 0;
    if (backend_is_aarch64(state)) return emit_aarch64_offset_address(state, "x0", "x0", offset, "x9");
    return emit_push_value(state) || emit_load_immediate(state, offset) || emit_binary_op(state, "+") ? -1 : 0;
}

static int expr_index_address(ExprParser *parser, int scale) {
    if (backend_is_aarch64(parser->state) && scale > 0 &&
        parser->current.kind == EXPR_TOKEN_NUMBER && !parser->current.number_is_floating &&
        (unsigned long long)parser->current.number_value <= 4095U / (unsigned)scale) {
        ExprParser probe = *parser;
        expr_next(&probe);
        if (expr_match_punct(&probe, "]")) {
            int offset = (int)parser->current.number_value * scale;
            *parser = probe;
            return emit_member_offset(parser->state, offset);
        }
    }
    return emit_push_value(parser->state) || expr_parse_expression(parser) ||
           expr_expect_punct(parser, "]") || emit_index_address(parser->state, scale) ? -1 : 0;
}

static int expr_parse_lvalue_suffixes(ExprParser *parser,
                                      int *byte_sized,
                                      int word_index,
                                      int current_is_address,
                                      const char *base_type) {
    char current_type[128];

    rt_copy_string(current_type, sizeof(current_type), base_type != 0 ? base_type : "");
    base_type = current_type;

    while (parser->current.kind == EXPR_TOKEN_PUNCT) {
        if (names_equal(parser->current.text, "[")) {
            int element_scale = array_index_scale(parser->state, base_type, word_index);
            int access_size = type_access_size(base_type, word_index);
            char element_type[128];

            copy_indexed_result_type(base_type, element_type, sizeof(element_type));

            if (current_is_address && type_is_pointer_like(base_type) && !member_result_decays_to_address(base_type)) {
                if (emit_load_from_address_register(parser->state,
                                                    backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                    access_size) != 0) {
                    return -1;
                }
            }
            expr_next(parser);
            if (expr_index_address(parser, element_scale)) return -1;
            *byte_sized = type_access_size(element_type, 0);
            word_index = 0;
            current_is_address = 1;
            rt_copy_string(current_type, sizeof(current_type), element_type);
            base_type = current_type;
            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                expr_is_index_or_arrow_text(parser->current.text) &&
                type_is_pointer_like(element_type) &&
                !member_result_decays_to_address(element_type)) {
                if (emit_load_from_address_register(parser->state,
                                                    backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                    *byte_sized) != 0) {
                    return -1;
                }
                current_is_address = 0;
            }
            continue;
        }
        if (names_equal(parser->current.text, ".") || names_equal(parser->current.text, "->")) {
            char member_name[64];
            char member_type[128];
            int offset;
            expr_next(parser);
            if (parser->current.kind != EXPR_TOKEN_IDENTIFIER) {
                backend_set_error(parser->state->backend, "unsupported assignment target in backend");
                return -1;
            }
            rt_copy_string(member_name, sizeof(member_name), parser->current.text);
            offset = member_byte_offset(parser->state, base_type, member_name);
            if (emit_member_offset(parser->state, offset)) return -1;
            copy_member_result_type(parser->state, base_type, member_name, member_type, sizeof(member_type));
            rt_copy_string(current_type, sizeof(current_type), member_type);
            base_type = current_type;
            word_index = member_prefers_word_index(member_name, base_type);
            *byte_sized = type_access_size(base_type, word_index);
            current_is_address = 1;
            expr_next(parser);
            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                names_equal(parser->current.text, "[") &&
                member_result_decays_to_address(member_type)) {
                continue;
            }
            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                expr_is_index_or_arrow_text(parser->current.text) &&
                type_is_pointer_like(base_type) &&
                !member_result_decays_to_address(base_type)) {
                if (emit_load_from_address_register(parser->state,
                                                    backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                    *byte_sized) != 0) {
                    return -1;
                }
                current_is_address = 0;
            }
            continue;
        }
        break;
    }
    return 0;
}

static int expr_parse_postfix_suffixes(ExprParser *parser, int word_index, int current_is_address, int load_final_address, const char *base_type) {
    int byte_sized = type_access_size(base_type, word_index);
    char current_type[128];

    rt_copy_string(current_type, sizeof(current_type), base_type != 0 ? base_type : "");
    base_type = current_type;

    for (;;) {
        if (expr_match_punct(parser, "[")) {
            char element_type[128];
            int element_scale = array_index_scale(parser->state, base_type, word_index);

            copy_indexed_result_type(base_type, element_type, sizeof(element_type));
            if (current_is_address && type_is_pointer_like(base_type) && !member_result_decays_to_address(base_type)) {
                if (emit_load_from_address_register(parser->state,
                                                    backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                    byte_sized) != 0) {
                    return -1;
                }
                current_is_address = 0;
            }
            if (expr_index_address(parser, element_scale)) return -1;
            current_is_address = 1;
            byte_sized = type_access_size(element_type, 0);
            word_index = 0;
            rt_copy_string(current_type, sizeof(current_type), element_type);
            base_type = current_type;
            load_final_address = member_result_decays_to_address(element_type) ? 0 : 1;

            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                expr_is_index_or_arrow_text(parser->current.text)) {
                if (type_is_pointer_like(element_type) && !member_result_decays_to_address(element_type)) {
                    if (emit_load_from_address_register(parser->state, backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                        byte_sized) != 0) {
                        return -1;
                    }
                    current_is_address = 0;
                }
            }
            continue;
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT &&
            (names_equal(parser->current.text, ".") || names_equal(parser->current.text, "->"))) {
            char member_name[64];
            char member_type[128];
            int offset;
            expr_next(parser);
            if (parser->current.kind != EXPR_TOKEN_IDENTIFIER) {
                backend_set_error(parser->state->backend, "unsupported expression syntax in backend");
                return -1;
            }
            rt_copy_string(member_name, sizeof(member_name), parser->current.text);
            offset = member_byte_offset(parser->state, base_type, member_name);
            if (emit_member_offset(parser->state, offset)) return -1;
            copy_member_result_type(parser->state, base_type, member_name, member_type, sizeof(member_type));
            rt_copy_string(current_type, sizeof(current_type), member_type);
            base_type = current_type;
            word_index = member_prefers_word_index(member_name, base_type);
            byte_sized = type_access_size(base_type, word_index);
            load_final_address = member_result_decays_to_address(base_type) ? 0 : 1;
            current_is_address = 1;
            expr_next(parser);
            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                names_equal(parser->current.text, "[") &&
                member_result_decays_to_address(member_type)) {
                continue;
            }
            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                expr_is_index_or_arrow_text(parser->current.text) &&
                type_is_pointer_like(base_type) &&
                !member_result_decays_to_address(base_type)) {
                if (emit_load_from_address_register(parser->state,
                                                    backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                    byte_sized) != 0) {
                    return -1;
                }
                current_is_address = 0;
            }
            continue;
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
            if (emit_indirect_postfix_call(parser, current_is_address, byte_sized) != 0) {
                return -1;
            }
            current_is_address = 0;
            load_final_address = 0;
            byte_sized = 0;
            word_index = 0;
            current_type[0] = '\0';
            base_type = current_type;
            continue;
        }
        break;
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT && expr_is_incdec_text(parser->current.text)) {
        int delta;

        if (!current_is_address) {
            backend_set_error(parser->state->backend, "unsupported expression syntax in backend");
            return -1;
        }

        delta = names_equal(parser->current.text, "++") ? 1 : -1;
        expr_next(parser);
        return emit_address_incdec(parser->state, base_type, byte_sized, delta, 1);
    }

    if (current_is_address && load_final_address) {
        return emit_load_from_address_register(parser->state, backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                               byte_sized);
    }
    return 0;
}

static int expr_parse_sizeof(ExprParser *parser) {
    long long size = 8;

    if (expr_match_punct(parser, "(")) {
        int identifier = parser->current.kind == EXPR_TOKEN_IDENTIFIER;
        if (parser->current.kind != EXPR_TOKEN_STRING &&
            (!identifier || lookup_name_type_text(parser->state, parser->current.text)[0] ||
             is_function_name(parser->state, parser->current.text))) {
            ExprParser probe = *parser;
            char type[128];
            expr_value_type(&probe, type, 1);
            if (type[0] && names_equal(probe.current.text, ")") &&
                !(identifier && text_contains(type, "[")) && !names_equal(parser->current.text, "*")) {
                *parser = probe;
                expr_next(parser);
                return emit_load_immediate(parser->state, type_storage_bytes_text(parser->state, type));
            }
        }
        const char *begin = parser->cursor - rt_strlen(parser->current.text);
        int numeric = parser->current.kind == EXPR_TOKEN_NUMBER && !parser->current.number_is_floating;
        if (parser->current.kind == EXPR_TOKEN_STRING) {
            size = (long long)parser->current.text_length + 1;
            expr_next(parser);
        } else if (parser->current.kind == EXPR_TOKEN_NUMBER || parser->current.kind == EXPR_TOKEN_CHAR) {
            ExprParser operand = *parser;
            char type_text[128];
            expr_infer_result_type(&operand, type_text, sizeof(type_text));
            size = type_storage_bytes_text(parser->state, type_text);
        } else if (parser->current.kind == EXPR_TOKEN_IDENTIFIER ||
                   (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "*"))) {
            char type_text[128];
            char identifier_name[COMPILER_IR_NAME_CAPACITY];
            int deref_count = 0;
            int had_deref = 0;
            int saw_suffix = 0;
            int known_type_found = 0;

            type_text[0] = '\0';
            identifier_name[0] = '\0';
            while (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "*")) {
                deref_count += 1;
                had_deref = 1;
                expr_next(parser);
            }
            if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                const char *known_type = lookup_name_type_text(parser->state, parser->current.text);
                known_type_found = known_type != 0 && known_type[0] != '\0';
                rt_copy_string(identifier_name, sizeof(identifier_name), parser->current.text);
                if (known_type_found) {
                    rt_copy_string(type_text, sizeof(type_text), known_type);
                    expr_next(parser);
                } else if (sizeof_token_is_type_specifier(parser->current.text)) {
                    rt_copy_string(type_text, sizeof(type_text), parser->current.text);
                    expr_next(parser);
                    if ((names_equal(type_text, "struct") || names_equal(type_text, "union") || names_equal(type_text, "enum")) &&
                        parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                        append_sizeof_type_token(type_text, sizeof(type_text), ":", parser->current.text);
                        expr_next(parser);
                    } else {
                        while (parser->current.kind == EXPR_TOKEN_IDENTIFIER &&
                               sizeof_token_is_type_specifier(parser->current.text)) {
                            append_sizeof_type_token(type_text, sizeof(type_text), " ", parser->current.text);
                            expr_next(parser);
                        }
                    }
                } else {
                    const char *alias = backend_alias_type(parser->state, parser->current.text);
                    rt_copy_string(type_text, sizeof(type_text), alias ? alias : parser->current.text);
                    expr_next(parser);
                }
                while (!known_type_found && expr_match_punct(parser, "*")) {
                    append_sizeof_type_token(type_text, sizeof(type_text), "", "*");
                }
                while (parser->current.kind == EXPR_TOKEN_PUNCT &&
                       (names_equal(parser->current.text, "[") || names_equal(parser->current.text, ".") ||
                        names_equal(parser->current.text, "->"))) {
                    saw_suffix = 1;
                    if (names_equal(parser->current.text, "[")) {
                        while (parser->current.kind != EXPR_TOKEN_EOF && !names_equal(parser->current.text, "]")) {
                            expr_next(parser);
                        }
                        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "]")) {
                            char indexed[128];
                            backend_copy_sizeof_indexed_type_text(type_text, indexed, sizeof(indexed));
                            rt_copy_string(type_text, sizeof(type_text), indexed);
                            expr_next(parser);
                        }
                        continue;
                    }
                    expr_next(parser);
                    if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                        char member_type[128];
                        copy_member_result_type(parser->state, type_text, parser->current.text, member_type, sizeof(member_type));
                        rt_copy_string(type_text, sizeof(type_text), member_type);
                        expr_next(parser);
                    } else {
                        break;
                    }
                }
            }
            while (deref_count > 0 && type_text[0] != '\0') {
                char deref_type[128];
                copy_dereferenced_type(type_text, deref_type, sizeof(deref_type));
                rt_copy_string(type_text, sizeof(type_text), deref_type);
                deref_count -= 1;
            }
            if (type_text[0] != '\0' && identifier_name[0] != '\0' && !saw_suffix && !had_deref && known_type_found) {
                size = guess_identifier_size(parser->state, identifier_name);
            } else if (type_text[0] != '\0') {
                size = type_storage_bytes_text(parser->state, type_text);
            }
        }
        if (parser->current.kind != EXPR_TOKEN_PUNCT || !names_equal(parser->current.text, ")")) {
            int depth = 0;
            while (parser->current.kind != EXPR_TOKEN_EOF) {
                if (parser->current.kind == EXPR_TOKEN_PUNCT) {
                    if (names_equal(parser->current.text, "(") || names_equal(parser->current.text, "[")) {
                        depth += 1;
                    } else if (names_equal(parser->current.text, ")")) {
                        if (depth == 0) {
                            break;
                        }
                        depth -= 1;
                    } else if (names_equal(parser->current.text, "]")) {
                        if (depth > 0) {
                            depth -= 1;
                        }
                    }
                }
                expr_next(parser);
            }
        }
        if (numeric && names_equal(parser->current.text, ")")) {
            size_t length = (size_t)(parser->cursor - 1 - begin);
            char operand[COMPILER_IR_LINE_CAPACITY];
            IrInteger integer;
            if (length < sizeof(operand)) {
                memcpy(operand, begin, length);
                operand[length] = '\0';
                if (ir_evaluate_integer(operand, 0, &integer) == 0)
                    size = integer.type == IR_LONG || integer.type == IR_ULONG ? 8 : 4;
            }
        }
        if (expr_expect_punct(parser, ")") != 0) {
            return -1;
        }
        return emit_load_immediate(parser->state, size);
    }

    if (parser->current.kind == EXPR_TOKEN_STRING) {
        size = (long long)parser->current.text_length + 1;
        expr_next(parser);
    } else {
        char type[128];
        expr_value_type(parser, type, 11);
        if (!type[0]) {
            backend_set_error(parser->state->backend, "unknown sizeof operand type");
            return -1;
        }
        size = type_storage_bytes_text(parser->state, type);
    }
    return emit_load_immediate(parser->state, size);
}

static int expr_parse_compound_literal(ExprParser *parser, int want_address, int *byte_sized_out) {
    ExprParser type_snapshot = *parser;
    char compound_type[128];
    char temp_name[COMPILER_IR_NAME_CAPACITY];
    char digits[32];
    int byte_sized = 0;

    compound_type[0] = '\0';
    expr_infer_result_type(&type_snapshot, compound_type, sizeof(compound_type));
    if (compound_type[0] == '\0') {
        rt_copy_string(compound_type, sizeof(compound_type), "int");
    }

    if (expr_expect_punct(parser, "(") != 0) {
        return -1;
    }

    while (parser->current.kind != EXPR_TOKEN_EOF) {
        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")")) {
            break;
        }
        expr_next(parser);
    }

    if (expr_expect_punct(parser, ")") != 0) {
        return -1;
    }

    rt_copy_string(temp_name, sizeof(temp_name), "__compound");
    rt_unsigned_to_string((unsigned long long)parser->state->label_counter, digits, sizeof(digits));
    parser->state->label_counter += 1U;
    rt_copy_string(temp_name + rt_strlen(temp_name), sizeof(temp_name) - rt_strlen(temp_name), digits);

    if (allocate_local(parser->state,
                       temp_name,
                       compound_type,
                       decl_slot_size(parser->state, compound_type),
                       decl_requires_object_storage(compound_type),
                       decl_pointer_depth(compound_type),
                       decl_char_based(compound_type),
                       should_prefer_word_index(temp_name, compound_type)) != 0) {
        return -1;
    }

    if (decl_requires_object_storage(compound_type)) {
        if (zero_initializer(parser->state, temp_name, decl_slot_size(parser->state, compound_type)) ||
            emit_initializer_value_at_offset(parser, parser->state, temp_name, 0, compound_type)) return -1;
        if (byte_sized_out) *byte_sized_out = 0;
        return emit_address_of_name(parser->state, temp_name);
    }
    byte_sized = type_access_size(compound_type, 1);
    if (expr_expect_punct(parser, "{") || emit_address_of_name(parser->state, temp_name) ||
        emit_push_value(parser->state)) return -1;
    if (names_equal(parser->current.text, "}")) {
        if (emit_load_immediate(parser->state, 0)) return -1;
    } else if (expr_parse_assignment(parser)) return -1;
    expr_match_punct(parser, ",");
    if (expr_expect_punct(parser, "}") || emit_pop_address_and_store(parser->state, byte_sized)) return -1;

    if (byte_sized_out != 0) {
        *byte_sized_out = byte_sized;
    }

    if (want_address) {
        return emit_address_of_name(parser->state, temp_name);
    }

    return 0;
}

static int expr_argument_is_direct_object_call(ExprParser *parser) {
    ExprParser lookahead = *parser;
    char name[COMPILER_IR_NAME_CAPACITY];

    if (lookahead.current.kind != EXPR_TOKEN_IDENTIFIER) {
        return 0;
    }
    rt_copy_string(name, sizeof(name), lookahead.current.text);
    expr_next(&lookahead);
    return lookahead.current.kind == EXPR_TOKEN_PUNCT &&
           names_equal(lookahead.current.text, "(") &&
           function_returns_object(parser->state, name);
}

static int expr_parse_object_value_address(ExprParser *parser) {
    if (expr_argument_is_direct_object_call(parser)) {
        return expr_parse_assignment(parser);
    }
    {
        int byte_sized = 0;
        return expr_parse_lvalue_address(parser, &byte_sized);
    }
}

int compare_scalar_zero(BackendState *state, const char *type) {
    /* Both signs of floating zero compare equal, but NaNs are true. */
    if (type_is_double_scalar(type) &&
        (backend_is_aarch64(state) ? arm_immediate(state, A64_LSL, 1, 0, 0, 1) :
         emit_instruction(state, "shlq $1, %rax"))) return -1;
    return emit_cmp_zero(state);
}

static int convert_scalar(BackendState *state, const char *source, const char *target) {
    int arm = backend_is_aarch64(state);
    if (names_equal(target, "_Bool"))
        return compare_scalar_zero(state, source) || emit_set_condition(state, "ne") ? -1 : 0;
    if (type_is_double_scalar(source) == type_is_double_scalar(target)) return 0;
    if (type_is_double_scalar(target)) {
        if (arm) {
            if (arm_float(state, type_is_unsigned_like(source) ? A64_UCVTF : A64_SCVTF, 0, 0, 0)) return -1;
            return arm_float(state, A64_FROM_DOUBLE, 0, 0, 0);
        }
        if (emit_instruction(state, "cvtsi2sdq %rax, %xmm0")) return -1;
        return emit_instruction(state, "movq %xmm0, %rax");
    }
    if (arm) {
        if (arm_float(state, A64_TO_DOUBLE, 0, 0, 0)) return -1;
        return arm_float(state, type_is_unsigned_like(target) ? A64_FCVTZU : A64_FCVTZS, 0, 0, 0);
    }
    if (emit_instruction(state, "movq %rax, %xmm0")) return -1;
    return emit_instruction(state, "cvttsd2siq %xmm0, %rax");
}

int emit_converted_expression(BackendState *state, const char *expr, const char *target) {
    ExprParser probe;
    char type[128];
    expr_begin(&probe, state, expr);
    expr_value_type(&probe, type, 1);
    if (emit_expression(state, expr)) return -1;
    return convert_scalar(state, type, target);
}

static const char *parameter_type(char code) {
    switch (code) {
        case 'd': return "double";
        case 'p': return "void*";
        case 'b': return "_Bool";
        case 'c': return "signed char";
        case 'C': return "unsigned char";
        case 's': return "short";
        case 'S': return "unsigned short";
        case 'i': return "int";
        case 'I': return "unsigned int";
        case 'l': return "long";
        case 'L': return "unsigned long";
        default: return 0;
    }
}

static int emit_scalar_argument(ExprParser *parser, char code, char *argument_type) {
    if (expr_parse_assignment(parser)) return -1;
    const char *formal = parameter_type(code);
    if (formal) {
        if (convert_scalar(parser->state, argument_type, formal)) return -1;
        if (!names_equal(formal, argument_type) && code != 'p' && code != 'b' &&
            normalize_assignment_result(parser->state, type_access_size(formal, 1))) return -1;
        rt_copy_string(argument_type, 128, formal);
    }
    return 0;
}

static int push_argument(BackendState *state) {
    return backend_is_aarch64(state) ? arm_push_argument(state) : emit_push_value(state);
}

static int expr_parse_call_arguments(ExprParser *parser, int *arg_count_out, int max_arg_count,
                                     unsigned long long *double_mask_out, unsigned long long wide_mask,
                                     int *sizes, const char *signature) {
    ExprParser type_snapshot = *parser;
    char argument_type[128];
    int tail_count = 0;
    unsigned long long tail_double_mask = 0ULL;
    expr_infer_result_type(&type_snapshot, argument_type, sizeof(argument_type));
    int object_argument = (starts_with(argument_type, "struct:") || starts_with(argument_type, "union:")) &&
                          !text_contains(argument_type, "*") && !text_contains(argument_type, "[");
    int slots = 1;
    int object_bytes = 0;

    if (!object_argument) {
        type_snapshot = *parser;
        expr_value_type(&type_snapshot, argument_type, 1);
    }

    int vector = backend_is_aarch64(parser->state) && *signature == 'V';
    if (vector) {
        if (arm_neon_value(parser, 16) ||
            arm_immediate(parser->state, A64_SUB, 1, ARM_SP, ARM_SP, 16) ||
            arm_vector(parser->state, V_STR, 16, ARM_SP, 0)) return -1;
    } else if (wide_mask & 1ULL) {
        if (backend_is_aarch64(parser->state) && !backend_is_darwin(parser->state) && (max_arg_count & 1)) {
            if (push_argument(parser->state)) return -1;
            ++slots;
        }
        if (u128_parse_assignment(parser) || push_argument(parser->state) ||
            (backend_is_aarch64(parser->state) ? arm_regs(parser->state, A64_MOV, 1, 0, 1, 0, 0) :
             emit_instruction(parser->state, "movq %rdx, %rax"))) return -1;
        ++slots;
    } else if (object_argument) {
        if (expr_parse_object_value_address(parser) != 0) {
            return -1;
        }
        object_bytes = arm_small_object(parser->state, argument_type);
        if (object_bytes && arm_load_object(parser->state, object_bytes)) return -1;
        if (object_bytes > 8) {
            if (push_argument(parser->state) || arm_regs(parser->state, A64_MOV, 1, 0, 1, 0, 0)) return -1;
            ++slots;
        }
    } else if (emit_scalar_argument(parser, *signature, argument_type)) return -1;

    if (!vector && push_argument(parser->state) != 0) {
        return -1;
    }

    if (slots > max_arg_count) {
        backend_set_error(parser->state->backend, "backend only supports up to 32 argument slots");
        return -1;
    }
    if (expr_match_punct(parser, ",")) {
        if (*signature && *signature != '.') ++signature;
        if (expr_parse_call_arguments(parser, &tail_count, max_arg_count - slots, &tail_double_mask,
                                      wide_mask >> 1, sizes + slots, signature))
            return -1;
    }

    *arg_count_out = tail_count + slots;
    if (backend_is_aarch64(parser->state)) {
        for (int i = 0; i < slots; ++i) sizes[i] = 8;
        if (slots == 1) sizes[0] = arm_arg_size(parser->state, argument_type);
        if (object_bytes > 8 || (object_bytes == 4 && backend_is_darwin(parser->state)))
            sizes[0] = object_bytes;
        if (object_bytes == 12 && backend_is_darwin(parser->state)) sizes[1] = 4;
        if (vector) sizes[0] = 16;
        else if (object_argument && !object_bytes) {
            int bytes = lookup_aggregate_size(parser->state, argument_type);
            if (bytes > 0) sizes[0] = -bytes;
        }
    }
    *double_mask_out = (tail_double_mask << slots) |
                       (vector || type_is_double_scalar(argument_type) ? 1ULL : 0ULL);
    return 0;
}

static int emit_move_call_arguments(BackendState *state, int *count, unsigned long long double_mask,
                                    const int *sizes, int hidden) {
    if (backend_is_aarch64(state)) return arm_move_arguments(state, count, double_mask, sizes, hidden);
    int arg_count = *count;
    const char x86_arg_regs[][5] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
    int register_arg_count = backend_register_arg_limit(state);
    int stack_arg_count;
    int stack_slot_size = backend_stack_slot_size(state);
    int reg_index;

    if (double_mask != 0ULL) {
        int argument_index;
        int gpr_count = 0;
        int xmm_count = 0;

        for (argument_index = 0; argument_index < arg_count; ++argument_index) {
            if ((double_mask & (1ULL << (unsigned int)argument_index)) != 0ULL) {
                xmm_count += 1;
            } else {
                gpr_count += 1;
            }
        }
        if (gpr_count > 6 || xmm_count > 8) {
            backend_set_error(state->backend, "mixed calls with stack arguments are not yet supported");
            return -1;
        }
        for (argument_index = arg_count - 1; argument_index >= 0; --argument_index) {
            int earlier_index;
            int bank_index = 0;
            int is_double = (double_mask & (1ULL << (unsigned int)argument_index)) != 0ULL;
            char line[32];

            for (earlier_index = 0; earlier_index < argument_index; ++earlier_index) {
                int earlier_double = (double_mask & (1ULL << (unsigned int)earlier_index)) != 0ULL;
                if (earlier_double == is_double) {
                    bank_index += 1;
                }
            }
            if (is_double) {
                if (emit_instruction(state, "popq %rax") != 0) {
                    return -1;
                }
                rt_copy_string(line, sizeof(line), "movq %rax, %xmm0");
                line[15] = (char)('0' + bank_index);
            } else {
                rt_copy_string(line, sizeof(line), "popq ");
                rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), x86_arg_regs[bank_index]);
            }
            if (emit_instruction(state, line) != 0) {
                return -1;
            }
        }
        return 0;
    }

    if (arg_count < register_arg_count) {
        register_arg_count = arg_count;
    }
    stack_arg_count = arg_count - register_arg_count;

    if (stack_arg_count == 0) {
        for (reg_index = register_arg_count - 1; reg_index >= 0; --reg_index) {
            char line[32];
            rt_copy_string(line, sizeof(line), "popq ");
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), x86_arg_regs[reg_index]);
            if (emit_instruction(state, line) != 0) {
                return -1;
            }
        }
        return 0;
    }

    for (reg_index = 0; reg_index < register_arg_count; ++reg_index) {
        char line[64];
        unsigned long long offset_bytes =
            (unsigned long long)(stack_arg_count + (register_arg_count - 1 - reg_index)) *
            (unsigned long long)stack_slot_size;
        char offset_text[32];
        const char *reg = x86_arg_regs[reg_index];

        rt_unsigned_to_string(offset_bytes, offset_text, sizeof(offset_text));
        rt_copy_string(line, sizeof(line), "movq ");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), offset_text);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), "(%rsp), ");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
    }
    return 0;
}

static int parse_atomic_pointer_argument(ExprParser *parser, int *byte_sized) {
    *byte_sized = 0;
    if (expr_match_punct(parser, "&")) {
        return expr_parse_lvalue_address(parser, byte_sized);
    }
    {
        ExprParser pointer_type_parser = *parser;
        char pointer_type[128];
        char deref_type[128];

        pointer_type[0] = '\0';
        deref_type[0] = '\0';
        expr_infer_result_type(&pointer_type_parser, pointer_type, sizeof(pointer_type));
        if (pointer_type[0] != '\0') {
            copy_dereferenced_type(pointer_type, deref_type, sizeof(deref_type));
            if (deref_type[0] != '\0') {
                *byte_sized = type_access_size(deref_type, should_prefer_word_index("", deref_type));
            }
        }
    }
    return expr_parse_assignment(parser);
}

/* The order argument has already been evaluated. Use acquire/release even
   for weaker orders, and a strong exclusive loop for weak compare-exchange. */
static int arm_atomic_extend(BackendState *state, int size) {
    if (size == -1 || size == -2 || size == -4) return normalize_assignment_result(state, size);
    return 0;
}

static int arm_atomic_update(BackendState *state, int size, ArmOp op, int compare) {
    int width = size < 0 ? -size : size;
    if (emit_pop_to_register(state, "x2") ||
        (compare && emit_pop_to_register(state, "x3")) ||
        emit_pop_to_register(state, "x1")) return -1;
    int saved = arm_suspend_operands(state);
    if (saved < 0) return -1;
    if (compare && emit_load_from_address_into_register(state, "x3", "x4", width)) return -1;
    if (emit_line(state, "1:") || arm_atomic(state, A64_LDAXR, width)) return -1;
    if (compare && (arm_regs(state, A64_CMP, 1, 0, 4, 0, 0) ||
                    arm_local_branch(state, 0x54000001U, ARM_FIX_BRANCH19, "2f", "b.ne 2f"))) return -1;
    if (arm_regs(state, op, 1, 5, op == A64_MOV ? 2 : 0, 2, 0) ||
        arm_atomic(state, A64_STLXR, width) ||
        arm_local_branch(state, 0x35000006U, ARM_FIX_BRANCH19, "1b", "cbnz w6, 1b")) return -1;
    if (compare) {
        if (arm_fixed(state, 0x52800020U, "mov w0, #1") ||
            arm_local_branch(state, 0x14000000U, ARM_FIX_BRANCH26, "3f", "b 3f") ||
            emit_line(state, "2:") || arm_fixed(state, 0xd5033f5fU, "clrex") ||
            emit_store_to_address_register(state, "x3", width) ||
            arm_fixed(state, 0x52800000U, "mov w0, #0") || emit_line(state, "3:")) return -1;
    } else if (arm_atomic_extend(state, size)) return -1;
    return arm_resume_operands(state, saved);
}

static int emit_atomic_store_to_address(BackendState *state, int byte_sized) {
    if (backend_is_aarch64(state)) {
        int width = byte_sized < 0 ? -byte_sized : byte_sized;
        if (emit_pop_to_register(state, "x0") || emit_pop_to_register(state, "x1")) return -1;
        return arm_atomic(state, A64_STLR, width);
    }
    return emit_pop_to_register(state, "%rax") == 0 &&
           emit_pop_to_register(state, "%rcx") == 0 &&
           emit_store_to_address_register(state, "%rcx", byte_sized) == 0 ? 0 : -1;
}

static int emit_atomic_load_from_address(BackendState *state, int byte_sized) {
    if (backend_is_aarch64(state)) {
        int width = byte_sized < 0 ? -byte_sized : byte_sized;
        if (emit_pop_to_register(state, "x1") || arm_atomic(state, A64_LDAR, width)) return -1;
        return arm_atomic_extend(state, byte_sized);
    }
    return emit_pop_to_register(state, "%rcx") == 0 &&
           emit_load_from_address_into_register(state, "%rcx", "%rax", byte_sized) == 0 ? 0 : -1;
}

static int emit_atomic_exchange_with_address(BackendState *state, int byte_sized) {
    char line[64];
    const char *opcode = "xchgq";
    const char *reg = "%rax";
    int access_size = byte_sized;

    if (backend_is_aarch64(state)) {
        return arm_atomic_update(state, byte_sized, A64_MOV, 0);
    }
    if (access_size == 0) {
        access_size = backend_stack_slot_size(state);
    } else if (access_size < 0) {
        access_size = -access_size;
    }
    if (access_size == 1) {
        opcode = "xchgb";
        reg = "%al";
    } else if (access_size == 2) {
        opcode = "xchgw";
        reg = "%ax";
    } else if (access_size == 4) {
        opcode = "xchgl";
        reg = "%eax";
    }

    if (emit_pop_to_register(state, "%rax") != 0 ||
        emit_pop_to_register(state, "%rcx") != 0) {
        return -1;
    }
    rt_copy_string(line, sizeof(line), opcode);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), " ");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", (%rcx)");
    return emit_instruction(state, line);
}

static int emit_atomic_fetch_add_with_address(BackendState *state, int byte_sized, int negate_value) {
    char line[64];
    const char *opcode = "lock xaddq";
    const char *reg = "%rax";
    int access_size = byte_sized;

    if (backend_is_aarch64(state)) {
        return arm_atomic_update(state, byte_sized, negate_value ? A64_SUB : A64_ADD, 0);
    }
    if (access_size == 0) {
        access_size = backend_stack_slot_size(state);
    } else if (access_size < 0) {
        access_size = -access_size;
    }
    if (access_size == 1) {
        opcode = "lock xaddb";
        reg = "%al";
    } else if (access_size == 2) {
        opcode = "lock xaddw";
        reg = "%ax";
    } else if (access_size == 4) {
        opcode = "lock xaddl";
        reg = "%eax";
    }
    if (emit_pop_to_register(state, "%rax") != 0 ||
        emit_pop_to_register(state, "%rcx") != 0) {
        return -1;
    }
    if (negate_value && emit_instruction(state, "negq %rax") != 0) {
        return -1;
    }
    rt_copy_string(line, sizeof(line), opcode);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), " ");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", (%rcx)");
    return emit_instruction(state, line);
}

static int emit_atomic_compare_exchange_with_address(BackendState *state, int byte_sized) {
    char line[64];
    const char *opcode = "lock cmpxchgq";
    const char *desired_reg = "%rdx";
    int access_size = byte_sized;

    if (backend_is_aarch64(state)) {
        return arm_atomic_update(state, byte_sized, A64_MOV, 1);
    }
    if (access_size == 0) {
        access_size = backend_stack_slot_size(state);
    } else if (access_size < 0) {
        access_size = -access_size;
    }
    if (access_size == 1) {
        opcode = "lock cmpxchgb";
        desired_reg = "%dl";
    } else if (access_size == 2) {
        opcode = "lock cmpxchgw";
        desired_reg = "%dx";
    } else if (access_size == 4) {
        opcode = "lock cmpxchgl";
        desired_reg = "%edx";
    }
    if (emit_pop_to_register(state, "%rdx") != 0 ||
        emit_pop_to_register(state, "%rsi") != 0 ||
        emit_pop_to_register(state, "%rcx") != 0 ||
        emit_load_from_address_into_register(state, "%rsi", "%rax", byte_sized) != 0) {
        return -1;
    }
    rt_copy_string(line, sizeof(line), opcode);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), " ");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), desired_reg);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", (%rcx)");
    if (emit_instruction(state, line) != 0 ||
        emit_instruction(state, "sete %r11b") != 0 ||
        emit_store_to_address_register(state, "%rsi", byte_sized) != 0 ||
        emit_instruction(state, "movzbq %r11b, %rax") != 0) {
        return -1;
    }
    return 0;
}

static int emit_atomic_address_value_builtin(ExprParser *parser, const char *name) {
    int byte_sized = 0;
    int is_store = names_equal(name, "__atomic_store_n");
    int is_exchange = names_equal(name, "__atomic_exchange_n");
    int is_fetch_add = names_equal(name, "__atomic_fetch_add");
    int is_fetch_sub = names_equal(name, "__atomic_fetch_sub");

    if (!is_store && !is_exchange && !is_fetch_add && !is_fetch_sub) {
        return 0;
    }
    if (expr_expect_punct(parser, "(") != 0) {
        return -1;
    }
    if (parse_atomic_pointer_argument(parser, &byte_sized) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        expr_expect_punct(parser, ")") != 0) {
        return -1;
    }
    backend_invalidate_block_cache(parser->state);
    if (is_store) {
        return emit_atomic_store_to_address(parser->state, byte_sized) == 0 ? 1 : -1;
    }
    if (is_exchange) {
        return emit_atomic_exchange_with_address(parser->state, byte_sized) == 0 ? 1 : -1;
    }
    return emit_atomic_fetch_add_with_address(parser->state, byte_sized, is_fetch_sub) == 0 ? 1 : -1;
}

static int emit_atomic_load_builtin(ExprParser *parser, const char *name) {
    int byte_sized = 0;

    if (!names_equal(name, "__atomic_load_n")) {
        return 0;
    }
    if (expr_expect_punct(parser, "(") != 0 ||
        parse_atomic_pointer_argument(parser, &byte_sized) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        expr_expect_punct(parser, ")") != 0) {
        return -1;
    }
    backend_invalidate_block_cache(parser->state);
    return emit_atomic_load_from_address(parser->state, byte_sized) == 0 ? 1 : -1;
}

static int emit_atomic_compare_exchange_builtin(ExprParser *parser, const char *name) {
    int object_byte_sized = 0;
    int expected_byte_sized = 0;

    if (!names_equal(name, "__atomic_compare_exchange_n")) {
        return 0;
    }
    if (expr_expect_punct(parser, "(") != 0 ||
        parse_atomic_pointer_argument(parser, &object_byte_sized) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        parse_atomic_pointer_argument(parser, &expected_byte_sized) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        emit_push_value(parser->state) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        expr_expect_punct(parser, ",") != 0 ||
        expr_parse_assignment(parser) != 0 ||
        expr_expect_punct(parser, ")") != 0) {
        return -1;
    }
    backend_invalidate_block_cache(parser->state);
    return emit_atomic_compare_exchange_with_address(parser->state, object_byte_sized) == 0 ? 1 : -1;
}

static int emit_sync_synchronize_builtin(ExprParser *parser, const char *name) {
    if (!names_equal(name, "__sync_synchronize")) {
        return 0;
    }
    if (expr_expect_punct(parser, "(") != 0 ||
        expr_expect_punct(parser, ")") != 0) {
        return -1;
    }
    backend_invalidate_block_cache(parser->state);
    return (backend_is_aarch64(parser->state) ? arm_fixed(parser->state, 0xd5033bbfU, "dmb ish") :
            emit_instruction(parser->state, "mfence")) == 0 ? 1 : -1;
}

static int emit_cleanup_call_arguments(BackendState *state, int arg_count) {
    char cleanup[64];
    int register_arg_count = backend_register_arg_limit(state);
    int stack_arg_count;
    unsigned long long cleanup_bytes;
    char digits[32];

    if (arg_count <= 0) {
        return 0;
    }
    if (arg_count < register_arg_count) {
        register_arg_count = arg_count;
    }
    stack_arg_count = arg_count - register_arg_count;
    if (!backend_is_aarch64(state) && stack_arg_count == 0) {
        return 0;
    }
    cleanup_bytes = (unsigned long long)(arg_count + (backend_is_aarch64(state) ? 0 : stack_arg_count)) *
                    (unsigned long long)backend_stack_slot_size(state);
    if (backend_is_aarch64(state)) {
        if (cleanup_bytes > 4095)
            return emit_aarch64_offset_address(state, "sp", "sp", (int)cleanup_bytes, "x9");
        return arm_immediate(state, A64_ADD, 1, ARM_SP, ARM_SP, (unsigned)cleanup_bytes);
    } else {
        rt_unsigned_to_string(cleanup_bytes, digits, sizeof(digits));
        rt_copy_string(cleanup, sizeof(cleanup), "addq $");
        rt_copy_string(cleanup + rt_strlen(cleanup), sizeof(cleanup) - rt_strlen(cleanup), digits);
        rt_copy_string(cleanup + rt_strlen(cleanup), sizeof(cleanup) - rt_strlen(cleanup), ", %rsp");
    }
    return emit_instruction(state, cleanup);
}

static int emit_indirect_postfix_call(ExprParser *parser, int current_is_address, int byte_sized) {
    int arg_count = 0;
    int sizes[32];
    unsigned long long double_mask = 0ULL;
    int register_arg_limit = backend_register_arg_limit(parser->state);
    int saved = backend_is_aarch64(parser->state) ? arm_suspend_operands(parser->state) : 0;
    if (saved < 0) return -1;

    if (current_is_address) {
        if (emit_load_from_address_register(parser->state,
                                            backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                            byte_sized) != 0) {
            return -1;
        }
    }
    if (push_argument(parser->state) != 0) {
        return -1;
    }

    (void)expr_match_punct(parser, "(");
    if (!(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")"))) {
        if (expr_parse_call_arguments(parser, &arg_count, 32, &double_mask, 0, sizes, "") != 0) {
            return -1;
        }
    }
    if (expr_expect_punct(parser, ")") != 0) {
        return -1;
    }

    if (!backend_is_aarch64(parser->state) && arg_count > register_arg_limit) {
        backend_set_error(parser->state->backend, "indirect calls with stack arguments are not supported");
        return -1;
    }
    if (emit_move_call_arguments(parser->state, &arg_count, double_mask, sizes, 0) != 0) {
        return -1;
    }

    if (backend_is_aarch64(parser->state)) {
        unsigned offset = (unsigned)arg_count * backend_stack_slot_size(parser->state);
        if (arm_memory(parser->state, 0, 8, 16, ARM_SP, ARM_NO_REG, offset) ||
            arm_fixed(parser->state, 0xd63f0200U, "blr x16") ||
            emit_cleanup_call_arguments(parser->state, arg_count + 1) != 0 ||
            arm_resume_operands(parser->state, saved)) {
            return -1;
        }
    } else {
        if (emit_instruction(parser->state, "popq %r11") != 0 ||
            emit_instruction(parser->state, "xor %eax, %eax") != 0 ||
            emit_instruction(parser->state, "call *%r11") != 0) {
            return -1;
        }
    }
    backend_invalidate_block_cache(parser->state);
    return 0;
}

static int emit_call_symbol(BackendState *state, const char *name) {
    char symbol[COMPILER_IR_NAME_CAPACITY];
    format_symbol_name(state, name, symbol, sizeof(symbol));
    backend_invalidate_block_cache(state);
    if (backend_is_aarch64(state)) return arm_call(state, symbol);
    if (emit_instruction(state, "xor %eax, %eax")) return -1;
    char line[96] = "call ";
    rt_copy_string(line + 5, sizeof(line) - 5, symbol);
    return emit_instruction(state, line);
}

int emit_named_call(ExprParser *parser, const char *name, const char *object_target_name) {
    int arg_count = 0;
    int sizes[32];
    unsigned long long double_mask = 0ULL;
    int hidden_arg_count = 0;
    int returns_object = function_returns_object(parser->state, name);
    const char *return_type = function_return_type(parser->state, name);
    const char *result_object = object_target_name;
    int saved = backend_is_aarch64(parser->state) ? arm_suspend_operands(parser->state) : 0;
    if (saved < 0) return -1;

    if (returns_object && (result_object == 0 || result_object[0] == '\0')) {
        if (find_local(parser->state, "__callret") >= 0) {
            result_object = "__callret";
        } else {
            backend_set_error(parser->state->backend, "object return call requires target storage");
            return -1;
        }
    }

    (void)expr_match_punct(parser, "(");
    if (returns_object) {
        if (emit_address_of_name(parser->state, result_object) != 0 ||
            push_argument(parser->state) != 0) {
            return -1;
        }
        hidden_arg_count = 1;
    }
    if (!(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")"))) {
        const char *signature = function_signature(parser->state, name);
        unsigned long long wide = function_wide_parameters(parser->state, name);
        int direct = 0;
        if (backend_is_aarch64(parser->state) && !returns_object && !wide && *signature) {
            direct = arm_direct_arguments(parser, signature);
            if (direct < 0) return -1;
            if (!direct && *signature == 'V' && !signature[1]) {
                int reduced = arm_neon_reduction(parser, name);
                if (reduced < 0) return -1;
                if (reduced) {
                    if (expr_expect_punct(parser, ")") || arm_resume_operands(parser->state, saved)) return -1;
                    return expr_parse_postfix_suffixes(parser, 0, 0, 0, return_type);
                }
                if (arm_neon_value(parser, 16) || arm_vector(parser->state, V_ORR, 0, 16, 16)) return -1;
                direct = 1;
            }
            if (!direct && !signature[1] && parameter_type(*signature)) {
                /* A single scalar result already occupies x0, even after a nested call. */
                ExprParser probe = *parser;
                char type[128];
                expr_value_type(&probe, type, 1);
                if (emit_scalar_argument(parser, *signature, type)) return -1;
                if (*signature == 'd' && arm_float(parser->state, A64_TO_DOUBLE, 0, 0, 0)) return -1;
                direct = 1;
            }
        }
        if (!direct && expr_parse_call_arguments(parser, &arg_count, 32 - hidden_arg_count, &double_mask,
                                                 wide, sizes + hidden_arg_count, signature)) return -1;
    }
    if (expr_expect_punct(parser, ")") != 0) {
        return -1;
    }

    arg_count += hidden_arg_count;
    double_mask <<= (unsigned int)hidden_arg_count;
    if (emit_move_call_arguments(parser->state, &arg_count, double_mask, sizes, hidden_arg_count) != 0) {
        return -1;
    }
    if (!returns_object && !backend_is_aarch64(parser->state) &&
        ((names_equal(name, "memcpy") && arg_count == 3) ||
         (names_equal(name, "memset") && arg_count == 3))) {
        if (names_equal(name, "memcpy")) {
            if (emit_instruction(parser->state, "movq %rdi, %rax") != 0 ||
                emit_instruction(parser->state, "movq %rdx, %rcx") != 0 ||
                emit_instruction(parser->state, "rep movsb") != 0) {
                return -1;
            }
        } else {
            if (emit_instruction(parser->state, "movq %rdi, %r8") != 0 ||
                emit_instruction(parser->state, "movl %esi, %eax") != 0 ||
                emit_instruction(parser->state, "movq %rdx, %rcx") != 0 ||
                emit_instruction(parser->state, "rep stosb") != 0 ||
                emit_instruction(parser->state, "movq %r8, %rax") != 0) {
                return -1;
            }
        }
        backend_invalidate_block_cache(parser->state);
        if (emit_cleanup_call_arguments(parser->state, arg_count) != 0) {
            return -1;
        }
        return expr_parse_postfix_suffixes(parser, 0, 0, 0, 0);
    }
    if (!backend_is_aarch64(parser->state)) {
        int stack_index;
        int register_arg_count = backend_register_arg_limit(parser->state);
        int stack_arg_count;
        int stack_slot_size = backend_stack_slot_size(parser->state);

        if (arg_count < register_arg_count) {
            register_arg_count = arg_count;
        }
        stack_arg_count = arg_count - register_arg_count;
        if (stack_arg_count > 0) {
            for (stack_index = 0; stack_index < stack_arg_count; ++stack_index) {
                char reload[64];
                char offset_text[32];
                unsigned long long offset_bytes = (unsigned long long)(stack_index * 2) *
                                                  (unsigned long long)stack_slot_size;
                rt_unsigned_to_string(offset_bytes, offset_text, sizeof(offset_text));
                rt_copy_string(reload, sizeof(reload), "movq ");
                rt_copy_string(reload + rt_strlen(reload), sizeof(reload) - rt_strlen(reload), offset_text);
                rt_copy_string(reload + rt_strlen(reload), sizeof(reload) - rt_strlen(reload), "(%rsp), %rax");
                if (emit_instruction(parser->state, reload) != 0 ||
                    emit_instruction(parser->state, "pushq %rax") != 0) {
                    return -1;
                }
            }
        }
    }

    if (emit_call_symbol(parser->state, name)) return -1;

    if (returns_object && arm_save_result(parser->state, return_type, arg_count)) return -1;
    if (type_is_double_scalar(return_type) &&
        (backend_is_aarch64(parser->state) ? arm_float(parser->state, A64_FROM_DOUBLE, 0, 0, 0) :
         emit_instruction(parser->state, "movq %xmm0, %rax")) != 0) {
        return -1;
    }

    if (emit_cleanup_call_arguments(parser->state, arg_count) != 0 ||
        (backend_is_aarch64(parser->state) && arm_resume_operands(parser->state, saved))) {
        return -1;
    }

    if (returns_object) {
        if (emit_address_of_name(parser->state, result_object) != 0) {
            return -1;
        }
        return expr_parse_postfix_suffixes(parser, 0, 1, 0, return_type);
    }

    return expr_parse_postfix_suffixes(parser, 0, 0, 0, return_type);
}

static int emit_named_object_call_to_pushed_address(ExprParser *parser, const char *name) {
    int arg_count = 1;
    int sizes[32];
    unsigned long long double_mask = 0ULL;
    int saved = 0;
    if (backend_is_aarch64(parser->state)) {
        if (emit_pop_to_register(parser->state, "x0")) return -1;
        saved = arm_suspend_operands(parser->state);
        if (saved < 0 || arm_push_argument(parser->state)) return -1;
    }

    (void)expr_match_punct(parser, "(");
    if (!(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")"))) {
        int explicit_arg_count = 0;
        if (expr_parse_call_arguments(parser, &explicit_arg_count, 31, &double_mask,
                                      function_wide_parameters(parser->state, name), sizes + 1,
                                      function_signature(parser->state, name)) != 0) {
            return -1;
        }
        arg_count += explicit_arg_count;
    }
    if (expr_expect_punct(parser, ")") != 0) {
        return -1;
    }

    double_mask <<= 1U;
    if (emit_move_call_arguments(parser->state, &arg_count, double_mask, sizes, 1) != 0) {
        return -1;
    }
    if (!backend_is_aarch64(parser->state)) {
        int stack_index;
        int register_arg_count = backend_register_arg_limit(parser->state);
        int stack_arg_count;
        int stack_slot_size = backend_stack_slot_size(parser->state);

        if (arg_count < register_arg_count) {
            register_arg_count = arg_count;
        }
        stack_arg_count = arg_count - register_arg_count;
        if (stack_arg_count > 0) {
            for (stack_index = 0; stack_index < stack_arg_count; ++stack_index) {
                char reload[64];
                char offset_text[32];
                unsigned long long offset_bytes = (unsigned long long)(stack_index * 2) *
                                                  (unsigned long long)stack_slot_size;
                rt_unsigned_to_string(offset_bytes, offset_text, sizeof(offset_text));
                rt_copy_string(reload, sizeof(reload), "movq ");
                rt_copy_string(reload + rt_strlen(reload), sizeof(reload) - rt_strlen(reload), offset_text);
                rt_copy_string(reload + rt_strlen(reload), sizeof(reload) - rt_strlen(reload), "(%rsp), %rax");
                if (emit_instruction(parser->state, reload) != 0 ||
                    emit_instruction(parser->state, "pushq %rax") != 0) {
                    return -1;
                }
            }
        }
    }

    if (emit_call_symbol(parser->state, name)) return -1;

    if (arm_save_result(parser->state, function_return_type(parser->state, name), arg_count)) return -1;
    if (emit_cleanup_call_arguments(parser->state, arg_count)) return -1;
    return backend_is_aarch64(parser->state) ? arm_resume_operands(parser->state, saved) : 0;
}

static int expr_parse_primary(ExprParser *parser) {
    if (parser->current.kind == EXPR_TOKEN_NUMBER || parser->current.kind == EXPR_TOKEN_CHAR) {
        long long value = parser->current.number_value;
        if (parser->current.number_is_floating &&
            backend_parse_double_literal_bits(parser->current.text, &value) != 0) {
            backend_set_error(parser->state->backend, "invalid floating literal in backend");
            return -1;
        }
        expr_next(parser);
        return emit_load_immediate(parser->state, value);
    }

    if (parser->current.kind == EXPR_TOKEN_STRING) {
        int result = emit_load_string_literal_bytes(parser->state, parser->current.text, parser->current.text_length);
        expr_next(parser);
        if (result != 0) {
            return -1;
        }
        return expr_parse_postfix_suffixes(parser, 0, 1, 0, 0);
    }

    if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
        char name[COMPILER_IR_NAME_CAPACITY];
        int saw_structish_suffix = 0;

        if (backend_is_aarch64(parser->state) && starts_with(parser->current.text, "__builtin_neon_"))
            return arm_neon_scalar(parser);

        rt_copy_string(name, sizeof(name), parser->current.text);
        expr_next(parser);

        if (names_equal(name, "sizeof")) {
            return expr_parse_sizeof(parser);
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
            if (backend_is_aarch64(parser->state) && (names_equal(name, "__builtin_ctzll") ||
                names_equal(name, "__builtin_clz") || names_equal(name, "__builtin_bswap64"))) {
                expr_next(parser);
                if (expr_parse_assignment(parser) || expr_expect_punct(parser, ")")) return -1;
                if (names_equal(name, "__builtin_bswap64")) return arm_vector(parser->state, V_REV, 0, 0, 0);
                if (names_equal(name, "__builtin_clz")) return arm_vector(parser->state, V_CLZ_W, 0, 0, 0);
                if (arm_vector(parser->state, V_RBIT, 0, 0, 0)) return -1;
                return arm_vector(parser->state, V_CLZ, 0, 0, 0);
            }
            if (names_equal(name, "__builtin_memcpy") || names_equal(name, "__builtin_memset"))
                return emit_named_call(parser, name + 10, 0);
            if (find_local(parser->state, name) < 0 && find_global(parser->state, name) < 0 &&
                (is_function_name(parser->state, name) || find_constant(parser->state, name) < 0)) {
                int atomic_builtin = emit_atomic_address_value_builtin(parser, name);
                if (atomic_builtin != 0) {
                    return atomic_builtin < 0 ? -1 : 0;
                }
                atomic_builtin = emit_atomic_load_builtin(parser, name);
                if (atomic_builtin != 0) {
                    return atomic_builtin < 0 ? -1 : 0;
                }
                atomic_builtin = emit_atomic_compare_exchange_builtin(parser, name);
                if (atomic_builtin != 0) {
                    return atomic_builtin < 0 ? -1 : 0;
                }
                atomic_builtin = emit_sync_synchronize_builtin(parser, name);
                if (atomic_builtin != 0) {
                    return atomic_builtin < 0 ? -1 : 0;
                }
                return emit_named_call(parser, name, 0);
            }

            if (emit_load_name(parser->state, name) || emit_indirect_postfix_call(parser, 0, 0)) return -1;
            return expr_parse_postfix_suffixes(parser, 0, 0, 0, 0);
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT &&
            (names_equal(parser->current.text, "++") || names_equal(parser->current.text, "--"))) {
            int delta = names_equal(parser->current.text, "++") ? 1 : -1;
            expr_next(parser);
            return emit_identifier_incdec(parser->state, name, delta, 1);
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT &&
            (names_equal(parser->current.text, ".") || names_equal(parser->current.text, "->"))) {
            saw_structish_suffix = 1;
        }

        if (backend_is_aarch64(parser->state) && parser->current.kind == EXPR_TOKEN_PUNCT &&
            expr_is_index_or_arrow_text(parser->current.text)) {
            int handled = arm_cached_access(parser, name, 0);
            if (handled) return handled < 0 ? -1 : 0;
        }

        if (!saw_structish_suffix && parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "[")) {
            char element_type[128];
            const char *base_type = lookup_name_type_text(parser->state, name);
            int handled = expr_try_cached_identifier_index(parser,
                                                           name,
                                                           base_type,
                                                           name_prefers_word_index(parser->state, name),
                                                           element_type,
                                                           sizeof(element_type));

            if (handled < 0) {
                return -1;
            }
            if (handled > 0) {
                return expr_parse_postfix_suffixes(parser,
                                                   0,
                                                   1,
                                                   member_result_decays_to_address(element_type) ? 0 : 1,
                                                   element_type);
            }
        }

        if (saw_structish_suffix) {
            if (names_equal(parser->current.text, ".") && emit_address_of_name(parser->state, name) != 0) {
                return -1;
            }
            if (names_equal(parser->current.text, "->") && emit_load_name(parser->state, name) != 0) {
                return -1;
            }
        } else if (emit_load_name(parser->state, name) != 0) {
            return -1;
        }
        return expr_parse_postfix_suffixes(parser,
                                           name_prefers_word_index(parser->state, name),
                                           saw_structish_suffix ? 1 : (find_local(parser->state, name) >= 0 &&
                                                                       parser->state->locals[find_local(parser->state, name)].is_array),
                                           saw_structish_suffix ? 1 : 0,
                                           lookup_name_type_text(parser->state, name));
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(") &&
        expr_looks_like_compound_literal(parser)) {
        return expr_parse_compound_literal(parser, 0, 0);
    }

    if (expr_match_punct(parser, "(")) {
        ExprParser grouped_type_parser = *parser;
        char grouped_type[128];

        grouped_type[0] = '\0';
        expr_infer_result_type(&grouped_type_parser, grouped_type, sizeof(grouped_type));
        if (expr_group_has_postfix_incdec(parser)) {
            int byte_sized = 0;
            int delta;

            if (expr_parse_lvalue_address(parser, &byte_sized) != 0 || expr_expect_punct(parser, ")") != 0) {
                return -1;
            }
            if (parser->current.kind != EXPR_TOKEN_PUNCT ||
                (!names_equal(parser->current.text, "++") && !names_equal(parser->current.text, "--"))) {
                backend_set_error(parser->state->backend, "unsupported expression syntax in backend");
                return -1;
            }
            delta = names_equal(parser->current.text, "++") ? 1 : -1;
            expr_next(parser);
            return emit_address_incdec(parser->state, grouped_type, byte_sized, delta, 1);
        }
        if (expr_parse_expression(parser) != 0 || expr_expect_punct(parser, ")") != 0) {
            return -1;
        }
        return expr_parse_postfix_suffixes(parser, 0, 0, 0, grouped_type[0] != '\0' ? grouped_type : 0);
    }

    backend_set_error(parser->state->backend, "unsupported primary expression in backend");
    return -1;
}

static int expr_parse_unary(ExprParser *parser) {
    char op[4];

    if (expr_looks_like_cast(parser)) {
        int saw_unsigned = 0;
        int saw_char = 0;
        int saw_short = 0;
        int saw_int = 0;
        int saw_long = 0;
        int saw_double = 0;
        int saw_pointer = 0;
        int saw_bool = 0;
        int cast_depth = 1;
        expr_next(parser);
        while (parser->current.kind != EXPR_TOKEN_EOF && cast_depth > 0) {
            if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
                cast_depth += 1;
            } else if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")")) {
                cast_depth -= 1;
            } else if (cast_depth == 1 && parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                if (names_equal(parser->current.text, "_Bool")) {
                    saw_bool = 1;
                } else if (names_equal(parser->current.text, "unsigned")) {
                    saw_unsigned = 1;
                } else if (names_equal(parser->current.text, "uint32_t")) {
                    saw_unsigned = 1;
                    saw_int = 1;
                } else if (names_equal(parser->current.text, "uint16_t")) {
                    saw_unsigned = 1;
                    saw_short = 1;
                } else if (names_equal(parser->current.text, "uint8_t")) {
                    saw_unsigned = 1;
                    saw_char = 1;
                } else if (names_equal(parser->current.text, "char")) {
                    saw_char = 1;
                } else if (names_equal(parser->current.text, "short")) {
                    saw_short = 1;
                } else if (names_equal(parser->current.text, "int")) {
                    saw_int = 1;
                } else if (names_equal(parser->current.text, "long")) {
                    saw_long = 1;
                } else if (names_equal(parser->current.text, "double")) {
                    saw_double = 1;
                }
            } else if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                       names_equal(parser->current.text, "*")) {
                saw_pointer = 1;
            }
            expr_next(parser);
        }
        if (cast_depth != 0) {
            backend_set_error(parser->state->backend, "unterminated cast expression in backend");
            return -1;
        }
        {
            char source_type[128];
            ExprParser source_snapshot = *parser;
            expr_value_type(&source_snapshot, source_type, 11);
            if (expr_parse_unary(parser) != 0) {
                return -1;
            }
            if (!saw_pointer && convert_scalar(parser->state, source_type,
                    saw_bool ? "_Bool" : saw_double ? "double" : saw_unsigned ? "unsigned long" : "long")) return -1;
        }
        if (!saw_pointer && saw_unsigned && saw_char) {
            return backend_is_aarch64(parser->state) ? arm_immediate(parser->state, A64_AND, 1, 0, 0, 255) :
                   emit_instruction(parser->state, "movzbl %al, %eax");
        }
        if (!saw_pointer && saw_unsigned && saw_short) {
            return backend_is_aarch64(parser->state) ? arm_immediate(parser->state, A64_AND, 1, 0, 0, 65535) :
                   emit_instruction(parser->state, "movzwl %ax, %eax");
        }
        if (!saw_pointer && !saw_unsigned && saw_char) {
            return normalize_assignment_result(parser->state, -1);
        }
        if (!saw_pointer && !saw_unsigned && saw_short) {
            return normalize_assignment_result(parser->state, -2);
        }
        if (!saw_pointer && !saw_long && (saw_int || saw_unsigned)) {
            return normalize_assignment_result(parser->state, saw_unsigned ? 4 : -4);
        }
        return 0;
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT &&
        expr_is_unary_prefix_text(parser->current.text)) {
        char operand_type[128];
        ExprParser operand_snapshot;
        int byte_load = 0;
        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);

        operand_snapshot = *parser;
        expr_value_type(&operand_snapshot, operand_type, 11);

        if (names_equal(op, "+")) {
            return expr_parse_unary(parser);
        }

        if (expr_is_incdec_text(op)) {
            int byte_sized = 0;
            int delta = names_equal(op, "++") ? 1 : -1;
            if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                char name[COMPILER_IR_NAME_CAPACITY];
                int local_index;

                rt_copy_string(name, sizeof(name), parser->current.text);
                local_index = find_local(parser->state, name);
                if (local_index >= 0 && parser->state->locals[local_index].cached_register >= 0 &&
                    (!parser->operand->next || !expr_is_index_or_arrow_text(parser->operand->next->token.text))) {
                    expr_next(parser);
                    return emit_identifier_incdec(parser->state, name, delta, 0);
                }
            }
            if (expr_parse_lvalue_address(parser, &byte_sized) != 0) {
                return -1;
            }
            return emit_address_incdec(parser->state, operand_type, byte_sized, delta, 0);
        }

        if (names_equal(op, "&")) {
            int byte_sized = 0;
            return expr_parse_lvalue_address(parser, &byte_sized);
        }

        if (names_equal(op, "*")) {
            if (backend_is_aarch64(parser->state)) {
                int handled = arm_load_cursor(parser);
                if (handled) return handled < 0 ? -1 : 0;
            }
            byte_load = expr_operand_prefers_byte_load(parser);
        }

        if (expr_parse_unary(parser) != 0) {
            return -1;
        }

        if (names_equal(op, "-")) {
            if (type_is_double_scalar(operand_type)) {
                if (backend_is_aarch64(parser->state)) {
                    return emit_load_immediate_register(parser->state, "x1", (long long)0x8000000000000000ULL) == 0 &&
                           arm_regs(parser->state, A64_EOR, 1, 0, 0, 1, 0) == 0 ? 0 : -1;
                }
                return emit_load_immediate_register(parser->state, "%rcx", (long long)0x8000000000000000ULL) == 0 &&
                       emit_instruction(parser->state, "xorq %rcx, %rax") == 0 ? 0 : -1;
            }
            return backend_is_aarch64(parser->state) ? arm_regs(parser->state, A64_NEG, 1, 0, 0, 0, 0) :
                   emit_instruction(parser->state, "negq %rax");
        }
        if (names_equal(op, "!")) {
            return compare_scalar_zero(parser->state, operand_type) == 0 && emit_set_condition(parser->state, "eq") == 0 ? 0 : -1;
        }
        if (names_equal(op, "~")) {
            return backend_is_aarch64(parser->state) ? arm_regs(parser->state, A64_MVN, 1, 0, 0, 0, 0) :
                   emit_instruction(parser->state, "notq %rax");
        }
        if (names_equal(op, "*")) {
            return emit_load_from_address_register(parser->state,
                                                   backend_is_aarch64(parser->state) ? "x0" : "%rax",
                                                   byte_load);
        }
    }

    return expr_parse_primary(parser);
}

static IrIntegerType promoted_integer(const char *type, int uns) {
    if (text_contains(type, "*") || text_contains(type, "[")) return IR_ULONG;
    if (text_contains(type, "char") || text_contains(type, "short")) return IR_INT;
    uns = uns || type_is_unsigned_like(type);
    if (text_contains(type, "long") || text_contains(type, "64")) return uns ? IR_ULONG : IR_LONG;
    return uns ? IR_UINT : IR_INT;
}

static IrIntegerType arithmetic_type(const char *lhs, int lhs_unsigned, const char *rhs, int rhs_unsigned) {
    IrIntegerType a = promoted_integer(lhs, lhs_unsigned);
    IrIntegerType b = promoted_integer(rhs, rhs_unsigned);
    return a > b ? a : b;
}

static int emit_binary_op_mode(BackendState *state, const char *op, int use_unsigned, int unsigned_32bit_result) {
    if (backend_is_aarch64(state)) {
        int left = arm_take_operand(state, 1);
        if (left < 0) return -1;

        if (unsigned_32bit_result && (names_equal(op, "/") || names_equal(op, "%") ||
                                     *op == '=' || *op == '!' || *op == '>' || *op == '<')) {
            if (arm_regs(state, A64_UXTW, 1, left, left, 0, 0) || arm_regs(state, A64_UXTW, 1, 0, 0, 0, 0)) return -1;
        }
        ArmOp code = names_equal(op, "+") ? A64_ADD : names_equal(op, "-") ? A64_SUB :
                     names_equal(op, "*") ? A64_MUL : names_equal(op, "&") ? A64_AND :
                     names_equal(op, "|") ? A64_ORR : names_equal(op, "^") ? A64_EOR :
                     names_equal(op, "<<") ? A64_LSL : A64_CMP;
        if (code != A64_CMP) {
            return arm_regs(state, code, !unsigned_32bit_result, 0, left, 0, 0);
        }
        if (names_equal(op, ">>")) return arm_regs(state, use_unsigned ? A64_LSR : A64_ASR, 1, 0, left, 0, 0);
        if (names_equal(op, "/") || names_equal(op, "%")) {
            if (arm_regs(state, use_unsigned ? A64_UDIV : A64_SDIV, 1, *op == '%' ? 3 : 0, left, 0, 0)) return -1;
            return *op == '%' ? arm_regs(state, A64_MSUB, 1, 0, 3, 0, left) : 0;
        }

        if (arm_regs(state, A64_CMP, 1, left, 0, 0, 0)) return -1;
        if (use_unsigned && names_equal(op, "<")) return emit_set_condition(state, "lo");
        if (use_unsigned && names_equal(op, "<=")) return emit_set_condition(state, "ls");
        if (use_unsigned && names_equal(op, ">")) return emit_set_condition(state, "hi");
        if (use_unsigned && names_equal(op, ">=")) return emit_set_condition(state, "hs");
        if (names_equal(op, "<")) return emit_set_condition(state, "lt");
        if (names_equal(op, "<=")) return emit_set_condition(state, "le");
        if (names_equal(op, ">")) return emit_set_condition(state, "gt");
        if (names_equal(op, ">=")) return emit_set_condition(state, "ge");
        if (names_equal(op, "==")) return emit_set_condition(state, "eq");
        if (names_equal(op, "!=")) return emit_set_condition(state, "ne");
    } else {
        if (emit_instruction(state, "movq %rax, %rcx") != 0 || emit_pop_to_register(state, "%rax") != 0) {
            return -1;
        }

        if (unsigned_32bit_result && (names_equal(op, "/") || names_equal(op, "%") ||
                                     *op == '=' || *op == '!' || *op == '>' || *op == '<')) {
            if (emit_instruction(state, "movl %eax, %eax") || emit_instruction(state, "movl %ecx, %ecx")) return -1;
        }
        if (names_equal(op, "+")) return emit_instruction(state, "addq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "-")) return emit_instruction(state, "subq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "*")) return emit_instruction(state, "imulq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "&")) return emit_instruction(state, "andq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "|")) return emit_instruction(state, "orq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "^")) return emit_instruction(state, "xorq %rcx, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, "<<")) return emit_instruction(state, "salq %cl, %rax") == 0 && (!unsigned_32bit_result || emit_instruction(state, "movl %eax, %eax") == 0) ? 0 : -1;
        if (names_equal(op, ">>")) return emit_instruction(state, use_unsigned ? "shrq %cl, %rax" : "sarq %cl, %rax");
        if (names_equal(op, "/") || names_equal(op, "%")) {
            if (use_unsigned) {
                if (emit_instruction(state, "xor %edx, %edx") != 0 || emit_instruction(state, "divq %rcx") != 0) {
                    return -1;
                }
            } else {
                if (emit_instruction(state, "cqto") != 0 || emit_instruction(state, "idivq %rcx") != 0) {
                    return -1;
                }
            }
            if (names_equal(op, "%")) {
                return emit_instruction(state, "movq %rdx, %rax");
            }
            return 0;
        }

        if (emit_instruction(state, "cmpq %rcx, %rax") != 0) {
            return -1;
        }
        if (use_unsigned && names_equal(op, "<")) return emit_set_condition(state, "b");
        if (use_unsigned && names_equal(op, "<=")) return emit_set_condition(state, "be");
        if (use_unsigned && names_equal(op, ">")) return emit_set_condition(state, "a");
        if (use_unsigned && names_equal(op, ">=")) return emit_set_condition(state, "ae");
        if (names_equal(op, "<")) return emit_set_condition(state, "l");
        if (names_equal(op, "<=")) return emit_set_condition(state, "le");
        if (names_equal(op, ">")) return emit_set_condition(state, "g");
        if (names_equal(op, ">=")) return emit_set_condition(state, "ge");
        if (names_equal(op, "==")) return emit_set_condition(state, "e");
        if (names_equal(op, "!=")) return emit_set_condition(state, "ne");
    }

    backend_set_error(state->backend, "unsupported binary operation in backend");
    return -1;
}

static int emit_double_binary_op(BackendState *state, const char *op) {
    int reverse_compare = names_equal(op, "<") || names_equal(op, "<=");

    if (backend_is_aarch64(state)) {
        int left = arm_take_operand(state, 1);
        if (left < 0 || arm_float(state, A64_TO_DOUBLE, 0, left, 0) ||
            arm_float(state, A64_TO_DOUBLE, 1, 0, 0)) return -1;
        ArmFloatOp arithmetic = names_equal(op, "+") ? A64_FADD : names_equal(op, "-") ? A64_FSUB :
                                names_equal(op, "*") ? A64_FMUL : names_equal(op, "/") ? A64_FDIV : A64_FCMP;
        if (arithmetic != A64_FCMP) {
            if (arm_float(state, arithmetic, 0, 0, 1)) return -1;
            return arm_float(state, A64_FROM_DOUBLE, 0, 0, 0);
        }
        if (names_equal(op, "%")) {
            backend_set_error(state->backend, "remainder is not defined for double expressions");
            return -1;
        }
        if (arm_float(state, A64_FCMP, 0, 1, 0)) {
            return -1;
        }
        if (names_equal(op, "<")) return emit_set_condition(state, "mi");
        if (names_equal(op, "<=")) return emit_set_condition(state, "ls");
        if (names_equal(op, ">")) return emit_set_condition(state, "gt");
        if (names_equal(op, ">=")) return emit_set_condition(state, "ge");
        if (names_equal(op, "==")) return emit_set_condition(state, "eq");
        if (names_equal(op, "!=")) return emit_set_condition(state, "ne");
        backend_set_error(state->backend, "unsupported double operation in backend");
        return -1;
    }
    if (emit_instruction(state, "movq %rax, %xmm1") != 0 ||
        emit_pop_to_register(state, "%rax") != 0 ||
        emit_instruction(state, "movq %rax, %xmm0") != 0) {
        return -1;
    }
    if (names_equal(op, "+")) {
        return emit_instruction(state, "addsd %xmm1, %xmm0") == 0 &&
               emit_instruction(state, "movq %xmm0, %rax") == 0 ? 0 : -1;
    }
    if (names_equal(op, "-")) {
        return emit_instruction(state, "subsd %xmm1, %xmm0") == 0 &&
               emit_instruction(state, "movq %xmm0, %rax") == 0 ? 0 : -1;
    }
    if (names_equal(op, "*")) {
        return emit_instruction(state, "mulsd %xmm1, %xmm0") == 0 &&
               emit_instruction(state, "movq %xmm0, %rax") == 0 ? 0 : -1;
    }
    if (names_equal(op, "/")) {
        return emit_instruction(state, "divsd %xmm1, %xmm0") == 0 &&
               emit_instruction(state, "movq %xmm0, %rax") == 0 ? 0 : -1;
    }
    if (names_equal(op, "%")) {
        backend_set_error(state->backend, "remainder is not defined for double expressions");
        return -1;
    }
    if (emit_instruction(state, reverse_compare ? "ucomisd %xmm0, %xmm1" : "ucomisd %xmm1, %xmm0") != 0) {
        return -1;
    }
    if (names_equal(op, "<") || names_equal(op, ">")) return emit_set_condition(state, "a");
    if (names_equal(op, "<=") || names_equal(op, ">=")) return emit_set_condition(state, "ae");
    if (names_equal(op, "==")) {
        return emit_instruction(state, "setnp %dl") == 0 &&
               emit_instruction(state, "sete %al") == 0 &&
               emit_instruction(state, "andb %dl, %al") == 0 &&
               emit_instruction(state, "movzbl %al, %eax") == 0 ? 0 : -1;
    }
    if (names_equal(op, "!=")) {
        return emit_instruction(state, "setp %dl") == 0 &&
               emit_instruction(state, "setne %al") == 0 &&
               emit_instruction(state, "orb %dl, %al") == 0 &&
               emit_instruction(state, "movzbl %al, %eax") == 0 ? 0 : -1;
    }
    backend_set_error(state->backend, "unsupported double operation in backend");
    return -1;
}

static int emit_binary_op(BackendState *state, const char *op) {
    return emit_binary_op_mode(state, op, 0, 0);
}

static int emit_compare_immediate(BackendState *state, const char *op, long long value, int use_unsigned) {
    char line[96];
    char digits[32];

    if (backend_is_aarch64(state) || value < -2147483648LL || value > 2147483647LL) {
        return 0;
    }
    if (value < 0) {
        rt_copy_string(digits, sizeof(digits), "-");
        rt_unsigned_to_string((unsigned long long)(-(value + 1LL)) + 1ULL, digits + 1, sizeof(digits) - 1U);
    } else {
        rt_unsigned_to_string((unsigned long long)value, digits, sizeof(digits));
    }
    rt_copy_string(line, sizeof(line), "cmpq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
    if (emit_instruction(state, line) != 0) {
        return -1;
    }
    if (use_unsigned && names_equal(op, "<")) return emit_set_condition(state, "b") == 0 ? 1 : -1;
    if (use_unsigned && names_equal(op, "<=")) return emit_set_condition(state, "be") == 0 ? 1 : -1;
    if (use_unsigned && names_equal(op, ">")) return emit_set_condition(state, "a") == 0 ? 1 : -1;
    if (use_unsigned && names_equal(op, ">=")) return emit_set_condition(state, "ae") == 0 ? 1 : -1;
    if (names_equal(op, "<")) return emit_set_condition(state, "l") == 0 ? 1 : -1;
    if (names_equal(op, "<=")) return emit_set_condition(state, "le") == 0 ? 1 : -1;
    if (names_equal(op, ">")) return emit_set_condition(state, "g") == 0 ? 1 : -1;
    if (names_equal(op, ">=")) return emit_set_condition(state, "ge") == 0 ? 1 : -1;
    return 0;
}

static int emit_shift_immediate(BackendState *state, const char *op, long long amount) {
    char line[64];
    char digits[32];

    if (amount < 0) {
        return -1;
    }
    amount &= 63LL;
    if (backend_is_aarch64(state)) {
        return arm_immediate(state, names_equal(op, "<<") ? A64_LSL : A64_LSR, 1, 0, 0, (unsigned)amount);
    }
    rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
    rt_copy_string(line, sizeof(line), names_equal(op, "<<") ? "salq $" : "shrq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
    return emit_instruction(state, line);
}

static int emit_multiply_immediate(BackendState *state, long long amount, int unsigned_32bit_result) {
    char line[96];
    char digits[32];
    unsigned long long magnitude;
    int shift = 0;

    if (amount == 0) {
        return emit_load_immediate(state, 0);
    }
    if (amount == 1) {
        return unsigned_32bit_result
                   ? normalize_assignment_result(state, 4)
                   : 0;
    }
    if (amount > 0) {
        magnitude = (unsigned long long)amount;
        while (((1ULL << (unsigned int)shift) < magnitude) && shift < 62) {
            shift += 1;
        }
        if ((1ULL << (unsigned int)shift) == magnitude) {
            if (emit_shift_immediate(state, "<<", shift)) return -1;
            if (unsigned_32bit_result) {
                return normalize_assignment_result(state, 4);
            }
            return 0;
        }
    }

    if (amount < 0) {
        char magnitude_text[32];
        rt_unsigned_to_string((unsigned long long)(-(amount + 1LL)) + 1ULL, magnitude_text, sizeof(magnitude_text));
        rt_copy_string(digits, sizeof(digits), "-");
        rt_copy_string(digits + rt_strlen(digits), sizeof(digits) - rt_strlen(digits), magnitude_text);
    } else {
        rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
    }
    if (backend_is_aarch64(state)) {
        if (emit_load_immediate_register(state, "x2", amount) != 0) {
            return -1;
        }
        if (arm_regs(state, A64_MUL, 1, 0, 0, 2, 0)) {
            return -1;
        }
        return unsigned_32bit_result ? normalize_assignment_result(state, 4) : 0;
    }
    if (amount < -2147483648LL || amount > 2147483647LL) {
        if (emit_load_immediate_register(state, "%rcx", amount) != 0) {
            return -1;
        }
        if (emit_instruction(state, "imulq %rcx, %rax") != 0) {
            return -1;
        }
    } else {
        rt_copy_string(line, sizeof(line), "imulq $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax, %rax");
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
    }
    return unsigned_32bit_result ? emit_instruction(state, "movl %eax, %eax") : 0;
}

static int emit_bitand_immediate(BackendState *state, long long amount) {
    char line[96];
    char digits[32];

    if (backend_is_aarch64(state)) {
        if (emit_load_immediate_register(state, "x2", amount) != 0) {
            return -1;
        }
        return arm_regs(state, A64_AND, 1, 0, 0, 2, 0);
    }

    if (amount >= -2147483648LL && amount <= 2147483647LL) {
        if (amount < 0) {
            char magnitude_text[32];
            rt_unsigned_to_string((unsigned long long)(-(amount + 1LL)) + 1ULL, magnitude_text, sizeof(magnitude_text));
            rt_copy_string(digits, sizeof(digits), "-");
            rt_copy_string(digits + rt_strlen(digits), sizeof(digits) - rt_strlen(digits), magnitude_text);
        } else {
            rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
        }
        rt_copy_string(line, sizeof(line), "andq $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
        return emit_instruction(state, line);
    }

    if (emit_load_immediate_register(state, "%rcx", amount) != 0) {
        return -1;
    }
    return emit_instruction(state, "andq %rcx, %rax");
}

static int emit_add_immediate(BackendState *state, long long amount, int unsigned_32bit_result) {
    char line[96];
    char digits[32];
    unsigned long long magnitude = amount < 0 ? 0ULL - (unsigned long long)amount : (unsigned long long)amount;
    const char *op;

    if (amount == 0) {
        return unsigned_32bit_result
                   ? normalize_assignment_result(state, 4)
                   : 0;
    }
    if (backend_is_aarch64(state)) {
        if (emit_load_immediate_register(state, "x2", amount) != 0 ||
            arm_regs(state, A64_ADD, 1, 0, 0, 2, 0)) {
            return -1;
        }
        return unsigned_32bit_result ? normalize_assignment_result(state, 4) : 0;
    }

    op = amount < 0 ? "subq $" : "addq $";
    if (magnitude <= 2147483647ULL) {
        rt_unsigned_to_string(magnitude, digits, sizeof(digits));
        rt_copy_string(line, sizeof(line), op);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
    } else {
        if (emit_load_immediate_register(state, "%rcx", amount) != 0 ||
            emit_instruction(state, "addq %rcx, %rax") != 0) {
            return -1;
        }
    }
    return unsigned_32bit_result ? emit_instruction(state, "movl %eax, %eax") : 0;
}

static int expr_try_match_punct(ExprParser *parser, const char *text) {
    if (parser->current.kind != EXPR_TOKEN_PUNCT || !names_equal(parser->current.text, text)) {
        return -1;
    }
    expr_next(parser);
    return 0;
}

static int expr_try_parse_grouped_identifier(ExprParser *parser, char *name, size_t name_size) {
    int grouped = 0;

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
        ExprParser snapshot = *parser;
        expr_next(&snapshot);
        if (snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
            expr_next(&snapshot);
            if (snapshot.current.kind == EXPR_TOKEN_PUNCT && names_equal(snapshot.current.text, ")")) {
                grouped = 1;
                expr_next(parser);
            }
        }
    }
    if (parser->current.kind != EXPR_TOKEN_IDENTIFIER) {
        return -1;
    }
    rt_copy_string(name, name_size, parser->current.text);
    expr_next(parser);
    if (grouped && expr_try_match_punct(parser, ")") != 0) {
        return -1;
    }
    return 0;
}

static int expr_try_parse_grouped_number(ExprParser *parser, long long *value_out) {
    int grouped = 0;

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
        grouped = 1;
        expr_next(parser);
    }
    if (parser->current.kind != EXPR_TOKEN_NUMBER) {
        return -1;
    }
    *value_out = parser->current.number_value;
    expr_next(parser);
    if (grouped && expr_try_match_punct(parser, ")") != 0) {
        return -1;
    }
    return 0;
}

static int expr_try_parse_rotr32_identifier(ExprParser *parser) {
    ExprParser snapshot = *parser;
    char name[COMPILER_IR_NAME_CAPACITY];
    char right_name[COMPILER_IR_NAME_CAPACITY];
    long long amount;
    long long width;
    long long right_amount;
    char line[64];
    char digits[32];

    if (expr_try_match_punct(&snapshot, "(") != 0 ||
        expr_try_match_punct(&snapshot, "(") != 0 ||
        expr_try_parse_grouped_identifier(&snapshot, name, sizeof(name)) != 0) {
        return 0;
    }
    if (expr_try_match_punct(&snapshot, ")") != 0 ||
        expr_try_match_punct(&snapshot, ">>") != 0 ||
        expr_try_parse_grouped_number(&snapshot, &amount) != 0) {
        return 0;
    }
    if (amount <= 0 || amount >= 32) {
        return 0;
    }
    if (expr_try_match_punct(&snapshot, ")") != 0 ||
        expr_try_match_punct(&snapshot, "|") != 0 ||
        expr_try_match_punct(&snapshot, "(") != 0 ||
        expr_try_match_punct(&snapshot, "(") != 0 ||
        expr_try_parse_grouped_identifier(&snapshot, right_name, sizeof(right_name)) != 0 ||
        !names_equal(right_name, name)) {
        return 0;
    }
    if (expr_try_match_punct(&snapshot, ")") != 0 ||
        expr_try_match_punct(&snapshot, "<<") != 0 ||
        expr_try_match_punct(&snapshot, "(") != 0 ||
        expr_try_parse_grouped_number(&snapshot, &width) != 0 ||
        width != 32) {
        return 0;
    }
    if (expr_try_match_punct(&snapshot, "-") != 0 ||
        expr_try_parse_grouped_number(&snapshot, &right_amount) != 0 ||
        right_amount != amount) {
        return 0;
    }
    if (expr_try_match_punct(&snapshot, ")") != 0 ||
        expr_try_match_punct(&snapshot, ")") != 0) {
        return 0;
    }
    if (snapshot.current.kind == EXPR_TOKEN_PUNCT && names_equal(snapshot.current.text, "^")) {
        return 0;
    }

    if (emit_load_name(parser->state, name) != 0) {
        return -1;
    }
    rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
    if (backend_is_aarch64(parser->state)) {
        if (arm_immediate(parser->state, A64_ROR, 0, 0, 0, (unsigned)amount) ||
            arm_regs(parser->state, A64_UXTW, 1, 0, 0, 0, 0)) {
            return -1;
        }
    } else {
        rt_copy_string(line, sizeof(line), "rorl $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %eax");
        if (emit_instruction(parser->state, line) != 0) {
            return -1;
        }
    }
    *parser = snapshot;
    return 1;
}

static int expr_parse_constant_additive(ExprParser *parser, IrInteger *value_out);

static int expr_parse_constant_primary(ExprParser *parser, IrInteger *value_out) {
    if ((parser->current.kind == EXPR_TOKEN_NUMBER && !parser->current.number_is_floating) ||
        parser->current.kind == EXPR_TOKEN_CHAR) {
        IrScalar scalar = parser->operand->scalar;
        value_out->value = parser->current.number_value;
        value_out->type = scalar == IR_U64 ? IR_ULONG : scalar == IR_I64 ? IR_LONG :
                          scalar == IR_U32 ? IR_UINT : IR_INT;
        expr_next(parser);
        return 0;
    }
    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
        expr_next(parser);
        if (expr_parse_constant_additive(parser, value_out) != 0) {
            return -1;
        }
        if (parser->current.kind != EXPR_TOKEN_PUNCT || !names_equal(parser->current.text, ")")) {
            return -1;
        }
        expr_next(parser);
        return 0;
    }
    return -1;
}

static int expr_parse_constant_unary(ExprParser *parser, IrInteger *value_out) {
    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "+")) {
        expr_next(parser);
        return expr_parse_constant_unary(parser, value_out);
    }
    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "-")) {
        expr_next(parser);
        if (expr_parse_constant_unary(parser, value_out) != 0) {
            return -1;
        }
        IrInteger zero = {0, IR_INT};
        return ir_apply_binary_op("-", zero, *value_out, value_out);
    }
    return expr_parse_constant_primary(parser, value_out);
}

static int expr_parse_constant_multiplicative(ExprParser *parser, IrInteger *value_out) {
    if (expr_parse_constant_unary(parser, value_out) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "*") || names_equal(parser->current.text, "/") ||
            names_equal(parser->current.text, "%"))) {
        char op[4];
        IrInteger rhs;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        if (expr_parse_constant_unary(parser, &rhs) || ir_apply_binary_op(op, *value_out, rhs, value_out)) {
            return -1;
        }
    }
    return 0;
}

static int expr_parse_constant_additive(ExprParser *parser, IrInteger *value_out) {
    if (expr_parse_constant_multiplicative(parser, value_out) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "+") || names_equal(parser->current.text, "-"))) {
        char op[4];
        IrInteger rhs;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        if (expr_parse_constant_multiplicative(parser, &rhs) || ir_apply_binary_op(op, *value_out, rhs, value_out)) {
            return -1;
        }
    }
    return 0;
}

static int expr_parse_chain(ExprParser *parser, int level, const char ops[][4], size_t op_count) {
    size_t i;

    switch (level) {
        case 0:
            if (expr_parse_unary(parser) != 0) {
                return -1;
            }
            break;
        case 1:
            if (expr_parse_multiplicative(parser) != 0) {
                return -1;
            }
            break;
        case 2:
            if (expr_parse_additive(parser) != 0) {
                return -1;
            }
            break;
        case 3:
            if (expr_parse_shift(parser) != 0) {
                return -1;
            }
            break;
        case 4:
            if (expr_parse_relational(parser) != 0) {
                return -1;
            }
            break;
        case 5:
            if (expr_parse_equality(parser) != 0) {
                return -1;
            }
            break;
        case 6:
            if (expr_parse_bitand(parser) != 0) {
                return -1;
            }
            break;
        case 7:
            if (expr_parse_bitxor(parser) != 0) {
                return -1;
            }
            break;
        default:
            backend_set_error(parser->state->backend, "unsupported expression precedence in backend");
            return -1;
    }

    for (;;) {
        int matched = 0;
        char op[4];

        if (parser->current.kind != EXPR_TOKEN_PUNCT) {
            break;
        }

        for (i = 0; i < op_count; ++i) {
            if (names_equal(parser->current.text, ops[i])) {
                matched = 1;
                break;
            }
        }
        if (!matched) {
            break;
        }

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        if (emit_push_value(parser->state) != 0) {
            return -1;
        }
        switch (level) {
            case 0:
                if (expr_parse_unary(parser) != 0) {
                    return -1;
                }
                break;
            case 1:
                if (expr_parse_multiplicative(parser) != 0) {
                    return -1;
                }
                break;
            case 2:
                if (expr_parse_additive(parser) != 0) {
                    return -1;
                }
                break;
            case 3:
                if (expr_parse_shift(parser) != 0) {
                    return -1;
                }
                break;
            case 4:
                if (expr_parse_relational(parser) != 0) {
                    return -1;
                }
                break;
            case 5:
                if (expr_parse_equality(parser) != 0) {
                    return -1;
                }
                break;
            case 6:
                if (expr_parse_bitand(parser) != 0) {
                    return -1;
                }
                break;
            case 7:
                if (expr_parse_bitxor(parser) != 0) {
                    return -1;
                }
                break;
            default:
                backend_set_error(parser->state->backend, "unsupported expression precedence in backend");
                return -1;
        }
        if (emit_binary_op(parser->state, op) != 0) {
            return -1;
        }
    }

    return 0;
}

static int expr_parse_multiplicative(ExprParser *parser) {
    char lhs_type[128];
    ExprParser lhs_snapshot = *parser;
    int lhs_unsigned = expr_snapshot_looks_unsigned(&lhs_snapshot);

    expr_value_type(&lhs_snapshot, lhs_type, 11);
    if (expr_parse_unary(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "*") || names_equal(parser->current.text, "/") ||
            names_equal(parser->current.text, "%"))) {
        char op[4];
        char rhs_type[128];
        ExprParser rhs_snapshot;
        ExprParser const_parser;
        int use_unsigned;
        int unsigned_32bit_result;
        int use_double;
        int rhs_unsigned;
        IrInteger immediate;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        rhs_snapshot = *parser;
        rhs_unsigned = expr_snapshot_looks_unsigned(&rhs_snapshot);
        expr_value_type(&rhs_snapshot, rhs_type, 11);
        use_double = type_is_double_scalar(lhs_type) || type_is_double_scalar(rhs_type);
        if (names_equal(op, "*") && !use_double) {
            const_parser = *parser;
            if (expr_parse_constant_unary(&const_parser, &immediate) == 0) {
                use_unsigned = lhs_unsigned ||
                               rhs_unsigned ||
                               type_is_unsigned_like(lhs_type) ||
                               type_is_unsigned_like(rhs_type);
                unsigned_32bit_result = use_unsigned &&
                                        lhs_type[0] != '\0' &&
                                        rhs_type[0] != '\0' &&
                                        !text_contains(lhs_type, "long") &&
                                        !text_contains(rhs_type, "long") &&
                                        !text_contains(lhs_type, "64") &&
                                        !text_contains(rhs_type, "64") &&
                                        !text_contains(lhs_type, "*") &&
                                        !text_contains(rhs_type, "*") &&
                                        !text_contains(lhs_type, "[") &&
                                        !text_contains(rhs_type, "[");
                *parser = const_parser;
                if (emit_multiply_immediate(parser->state, immediate.value, unsigned_32bit_result) != 0) {
                    return -1;
                }
                rt_copy_string(lhs_type, sizeof(lhs_type), unsigned_32bit_result ? "unsigned int" : (use_unsigned ? "unsigned long" : "int"));
                lhs_unsigned = use_unsigned;
                continue;
            }
        }
        if (use_double && convert_scalar(parser->state, lhs_type, "double")) return -1;
        if (emit_push_value(parser->state) != 0) {
            return -1;
        }
        if (expr_parse_unary(parser) != 0) {
            return -1;
        }
        if (use_double && convert_scalar(parser->state, rhs_type, "double")) return -1;
        IrIntegerType common = arithmetic_type(lhs_type, lhs_unsigned, rhs_type, rhs_unsigned);
        use_unsigned = common == IR_ULONG || common == IR_UINT;
        unsigned_32bit_result = common == IR_UINT;
        if ((use_double ? emit_double_binary_op(parser->state, op)
                        : emit_binary_op_mode(parser->state, op, use_unsigned, unsigned_32bit_result)) != 0) {
            return -1;
        }
        rt_copy_string(lhs_type, sizeof(lhs_type), use_double ? "double" : (unsigned_32bit_result ? "unsigned int" : (use_unsigned ? "unsigned long" : "int")));
        lhs_unsigned = use_unsigned;
    }
    return 0;
}

static int expr_parse_additive(ExprParser *parser) {
    char lhs_type[128];
    ExprParser lhs_snapshot = *parser;
    int lhs_unsigned = expr_snapshot_looks_unsigned(&lhs_snapshot);

    expr_value_type(&lhs_snapshot, lhs_type, 10);
    if (expr_parse_multiplicative(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "+") || names_equal(parser->current.text, "-"))) {
        char op[4];
        char rhs_type[128];
        ExprParser rhs_snapshot;
        ExprParser const_parser;
        int lhs_pointer_like;
        int rhs_pointer_like;
        int use_unsigned;
        int unsigned_32bit_result;
        int use_double;
        int rhs_unsigned;
        IrInteger immediate;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        lhs_pointer_like = lhs_type[0] != '\0' && (text_contains(lhs_type, "*") || text_contains(lhs_type, "["));
        rhs_snapshot = *parser;
        rhs_unsigned = expr_snapshot_looks_unsigned(&rhs_snapshot);
        expr_value_type(&rhs_snapshot, rhs_type, 10);
        use_double = type_is_double_scalar(lhs_type) || type_is_double_scalar(rhs_type);
        const_parser = *parser;
        if (!lhs_pointer_like && !use_double && expr_parse_constant_multiplicative(&const_parser, &immediate) == 0) {
            use_unsigned = lhs_unsigned ||
                           rhs_unsigned ||
                           type_is_unsigned_like(lhs_type) ||
                           type_is_unsigned_like(rhs_type);
            unsigned_32bit_result = use_unsigned &&
                                    lhs_type[0] != '\0' &&
                                    rhs_type[0] != '\0' &&
                                    !text_contains(lhs_type, "long") &&
                                    !text_contains(rhs_type, "long") &&
                                    !text_contains(lhs_type, "64") &&
                                    !text_contains(rhs_type, "64") &&
                                    !text_contains(lhs_type, "*") &&
                                    !text_contains(rhs_type, "*") &&
                                    !text_contains(lhs_type, "[") &&
                                    !text_contains(rhs_type, "[");
            *parser = const_parser;
            if (names_equal(op, "-")) {
                immediate.value = (long long)(0ULL - (unsigned long long)immediate.value);
            }
            if (emit_add_immediate(parser->state, immediate.value, unsigned_32bit_result) != 0) {
                return -1;
            }
            rt_copy_string(lhs_type, sizeof(lhs_type), unsigned_32bit_result ? "unsigned int" : (use_unsigned ? "unsigned long" : "int"));
            lhs_unsigned = use_unsigned;
            continue;
        }
        if (use_double && convert_scalar(parser->state, lhs_type, "double")) return -1;
        if (emit_push_value(parser->state) != 0) {
            return -1;
        }

        use_unsigned = lhs_unsigned || rhs_unsigned;
        if (expr_parse_multiplicative(parser) != 0) {
            return -1;
        }
        if (use_double && convert_scalar(parser->state, rhs_type, "double")) return -1;
        use_unsigned = use_unsigned || type_is_unsigned_like(lhs_type) || type_is_unsigned_like(rhs_type);
        unsigned_32bit_result = use_unsigned &&
                                lhs_type[0] != '\0' &&
                                rhs_type[0] != '\0' &&
                                !text_contains(lhs_type, "long") &&
                                !text_contains(rhs_type, "long") &&
                                !text_contains(lhs_type, "64") &&
                                !text_contains(rhs_type, "64") &&
                                !text_contains(lhs_type, "*") &&
                                !text_contains(rhs_type, "*") &&
                                !text_contains(lhs_type, "[") &&
                                !text_contains(rhs_type, "[");

        rhs_pointer_like = rhs_type[0] != '\0' && (text_contains(rhs_type, "*") || text_contains(rhs_type, "["));

        if (lhs_pointer_like && rhs_pointer_like && names_equal(op, "-")) {
            int scale = array_index_scale(parser->state, lhs_type, should_prefer_word_index("", lhs_type));
            if (emit_binary_op(parser->state, "-") != 0) return -1;
            if (scale > 1 && (emit_push_value(parser->state) != 0 ||
                              emit_load_immediate(parser->state, scale) != 0 ||
                              emit_binary_op(parser->state, "/") != 0)) return -1;
            rt_copy_string(lhs_type, sizeof(lhs_type), "long");
            lhs_unsigned = 0;
            continue;
        }
        if (lhs_pointer_like && !rhs_pointer_like) {
            int scale = array_index_scale(parser->state, lhs_type, should_prefer_word_index("", lhs_type));
            if (emit_scale_current_value(parser->state, scale) != 0) {
                return -1;
            }
        } else if (names_equal(op, "+") && !lhs_pointer_like && rhs_pointer_like) {
            int scale = array_index_scale(parser->state, rhs_type, should_prefer_word_index("", rhs_type));
            if (emit_scale_top_of_stack(parser->state, scale) != 0) {
                return -1;
            }
            rt_copy_string(lhs_type, sizeof(lhs_type), rhs_type);
        } else if (!lhs_pointer_like || rhs_pointer_like) {
            rt_copy_string(lhs_type, sizeof(lhs_type), use_double ? "double" : (unsigned_32bit_result ? "unsigned int" : (use_unsigned ? "unsigned long" : "int")));
        }
        lhs_unsigned = use_unsigned;

        if ((use_double ? emit_double_binary_op(parser->state, op)
                : emit_binary_op_mode(parser->state, op, use_unsigned, unsigned_32bit_result && !lhs_pointer_like && !rhs_pointer_like)) != 0) {
            return -1;
        }
    }
    return 0;
}

static int expr_parse_shift(ExprParser *parser) {
    char lhs_type[128];
    ExprParser lhs_snapshot = *parser;
    int lhs_unsigned = expr_snapshot_looks_unsigned(&lhs_snapshot);

    expr_infer_result_type(&lhs_snapshot, lhs_type, sizeof(lhs_type));
    if (expr_parse_additive(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "<<") || names_equal(parser->current.text, ">>"))) {
        char op[4];
        ExprParser const_parser;
        IrInteger shift_amount;
        int unsigned_32bit_result;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        lhs_unsigned = lhs_unsigned || type_is_unsigned_like(lhs_type);
        unsigned_32bit_result = lhs_unsigned &&
                                lhs_type[0] != '\0' &&
                                !text_contains(lhs_type, "long") &&
                                !text_contains(lhs_type, "64") &&
                                !text_contains(lhs_type, "*") &&
                                !text_contains(lhs_type, "[");
        const_parser = *parser;
        if ((lhs_unsigned || names_equal(op, "<<")) && expr_parse_constant_additive(&const_parser, &shift_amount) == 0 &&
            shift_amount.value >= 0 && shift_amount.value < 64) {
            *parser = const_parser;
            if (emit_shift_immediate(parser->state, op, shift_amount.value) != 0) {
                return -1;
            }
            if (unsigned_32bit_result &&
                normalize_assignment_result(parser->state, 4) != 0) {
                return -1;
            }
            if (unsigned_32bit_result) {
                rt_copy_string(lhs_type, sizeof(lhs_type), "unsigned int");
            }
            continue;
        }
        if (emit_push_value(parser->state) != 0 ||
            expr_parse_additive(parser) != 0 ||
            emit_binary_op_mode(parser->state, op, lhs_unsigned, unsigned_32bit_result) != 0) {
            return -1;
        }
        if (unsigned_32bit_result) {
            rt_copy_string(lhs_type, sizeof(lhs_type), "unsigned int");
        }
    }
    return 0;
}

static int expr_parse_relational(ExprParser *parser) {
    char lhs_type[128];
    ExprParser lhs_snapshot = *parser;
    int lhs_unsigned = expr_snapshot_looks_unsigned(&lhs_snapshot);

    expr_value_type(&lhs_snapshot, lhs_type, 8);
    if (lhs_type[0]) lhs_unsigned = type_is_unsigned_like(lhs_type);
    if (text_contains(lhs_type, "__int128") && !text_contains(lhs_type, "*"))
        return u128_parse_comparison(parser, lhs_unsigned);
    if (expr_parse_shift(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "<") || names_equal(parser->current.text, ">") ||
            names_equal(parser->current.text, "<=") || names_equal(parser->current.text, ">="))) {
        char op[4];
        char rhs_type[128];
        ExprParser rhs_snapshot;
        ExprParser const_parser;
        IrInteger immediate;
        int use_unsigned;
        int use_double;
        int rhs_unsigned;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        rhs_snapshot = *parser;
        rhs_unsigned = expr_snapshot_looks_unsigned(&rhs_snapshot);
        expr_value_type(&rhs_snapshot, rhs_type, 8);
        if (rhs_type[0]) rhs_unsigned = type_is_unsigned_like(rhs_type);
        use_double = type_is_double_scalar(lhs_type) || type_is_double_scalar(rhs_type);
        const_parser = *parser;
        IrIntegerType common = arithmetic_type(lhs_type, lhs_unsigned, rhs_type, rhs_unsigned);
        use_unsigned = common == IR_UINT || common == IR_ULONG;
        if (!use_double && common != IR_UINT && expr_parse_constant_additive(&const_parser, &immediate) == 0) {
            int compared;
            compared = emit_compare_immediate(parser->state, op, immediate.value, use_unsigned);
            if (compared < 0) {
                return -1;
            }
            if (compared > 0) {
                *parser = const_parser;
                rt_copy_string(lhs_type, sizeof(lhs_type), "int");
                lhs_unsigned = 0;
                continue;
            }
        }
        if (use_double && convert_scalar(parser->state, lhs_type, "double")) return -1;
        if (emit_push_value(parser->state) != 0) {
            return -1;
        }
        if (expr_parse_shift(parser) != 0) {
            return -1;
        }
        if (use_double && convert_scalar(parser->state, rhs_type, "double")) return -1;
        if ((use_double ? emit_double_binary_op(parser->state, op)
                : emit_binary_op_mode(parser->state, op, use_unsigned, common == IR_UINT)) != 0) {
            return -1;
        }
        rt_copy_string(lhs_type, sizeof(lhs_type), "int");
        lhs_unsigned = 0;
    }
    return 0;
}

static int expr_parse_equality(ExprParser *parser) {
    char lhs_type[128];
    ExprParser lhs_snapshot = *parser;

    expr_value_type(&lhs_snapshot, lhs_type, 7);
    if (expr_parse_relational(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "==") || names_equal(parser->current.text, "!="))) {
        char op[4];
        char rhs_type[128];
        ExprParser rhs_snapshot;
        int use_double;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        rhs_snapshot = *parser;
        expr_value_type(&rhs_snapshot, rhs_type, 7);
        use_double = type_is_double_scalar(lhs_type) || type_is_double_scalar(rhs_type);
        if ((use_double && convert_scalar(parser->state, lhs_type, "double")) ||
            emit_push_value(parser->state) != 0 ||
            expr_parse_relational(parser) != 0 ||
            (use_double && convert_scalar(parser->state, rhs_type, "double")) ||
            (use_double ? emit_double_binary_op(parser->state, op)
                        : emit_binary_op_mode(parser->state, op, 0, arithmetic_type(lhs_type, 0, rhs_type, 0) == IR_UINT)) != 0) {
            return -1;
        }
        rt_copy_string(lhs_type, sizeof(lhs_type), "int");
    }
    return 0;
}

static int expr_parse_bitand(ExprParser *parser) {
    if (expr_parse_equality(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "&")) {
        ExprParser const_parser;
        IrInteger immediate;

        expr_next(parser);
        const_parser = *parser;
        if (expr_parse_constant_unary(&const_parser, &immediate) == 0) {
            *parser = const_parser;
            if (emit_bitand_immediate(parser->state, immediate.value) != 0) {
                return -1;
            }
            continue;
        }
        if (emit_push_value(parser->state) != 0 ||
            expr_parse_equality(parser) != 0 ||
            emit_binary_op(parser->state, "&") != 0) {
            return -1;
        }
    }
    return 0;
}

static int expr_parse_bitxor(ExprParser *parser) {
    const char ops[][4] = {"^"};
    return expr_parse_chain(parser, 6, ops, sizeof(ops) / sizeof(ops[0]));
}

static int expr_parse_bitor(ExprParser *parser) {
    const char ops[][4] = {"|"};
    int rotated = expr_try_parse_rotr32_identifier(parser);
    if (rotated != 0) {
        return rotated < 0 ? -1 : 0;
    }
    return expr_parse_chain(parser, 7, ops, sizeof(ops) / sizeof(ops[0]));
}

static int expr_make_logic_label(BackendState *state, const char *prefix, char *buffer, size_t buffer_size) {
    char digits[32];
    rt_copy_string(buffer, buffer_size, prefix);
    rt_unsigned_to_string((unsigned long long)state->label_counter, digits, sizeof(digits));
    state->label_counter += 1U;
    rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
    return 0;
}

static int compare_operand_zero(ExprParser *probe, int min) {
    char type[128];
    expr_value_type(probe, type, min);
    return compare_scalar_zero(probe->state, type);
}

static int expr_parse_logical_and(ExprParser *parser) {
    ExprParser probe = *parser;
    if (expr_parse_bitor(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "&&")) {
        char false_label[32];
        char end_label[32];
        char asm_label[128];

        expr_make_logic_label(parser->state, "land_false", false_label, sizeof(false_label));
        expr_make_logic_label(parser->state, "land_end", end_label, sizeof(end_label));
        expr_next(parser);
        if (compare_operand_zero(&probe, 3) != 0) {
            return -1;
        }
        probe = *parser;
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b.eq" : "je");
        if (emit_jump_to_label(parser->state, asm_label, false_label) != 0 || expr_parse_bitor(parser) != 0) {
            return -1;
        }
        if (compare_operand_zero(&probe, 3) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b.eq" : "je");
        if (emit_jump_to_label(parser->state, asm_label, false_label) != 0 ||
            emit_load_immediate(parser->state, 1) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b" : "jmp");
        if (emit_jump_to_label(parser->state, asm_label, end_label) != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), false_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0 || emit_load_immediate(parser->state, 0) != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), end_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0) {
            return -1;
        }
    }

    return 0;
}

static int expr_parse_logical_or(ExprParser *parser) {
    ExprParser probe = *parser;
    if (expr_parse_logical_and(parser) != 0) {
        return -1;
    }

    while (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "||")) {
        char true_label[32];
        char end_label[32];
        char asm_label[128];

        expr_make_logic_label(parser->state, "lor_true", true_label, sizeof(true_label));
        expr_make_logic_label(parser->state, "lor_end", end_label, sizeof(end_label));
        expr_next(parser);
        if (compare_operand_zero(&probe, 2) != 0) {
            return -1;
        }
        probe = *parser;
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b.ne" : "jne");
        if (emit_jump_to_label(parser->state, asm_label, true_label) != 0 || expr_parse_logical_and(parser) != 0) {
            return -1;
        }
        if (compare_operand_zero(&probe, 2) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b.ne" : "jne");
        if (emit_jump_to_label(parser->state, asm_label, true_label) != 0 ||
            emit_load_immediate(parser->state, 0) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b" : "jmp");
        if (emit_jump_to_label(parser->state, asm_label, end_label) != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), true_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0 || emit_load_immediate(parser->state, 1) != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), end_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0) {
            return -1;
        }
    }

    return 0;
}

static int conditional_arm(ExprParser *parser, int object, const char *target) {
    if (object) return expr_parse_object_value_address(parser);
    ExprParser probe = *parser;
    char source[128];
    expr_value_type(&probe, source, 1);
    if (expr_parse_assignment(parser) || convert_scalar(parser->state, source, target)) return -1;
    if (names_equal(target, "unsigned int") && !names_equal(source, target))
        return normalize_assignment_result(parser->state, 4);
    return 0;
}

static int expr_parse_conditional(ExprParser *parser) {
    ExprParser condition = *parser;
    if (expr_parse_logical_or(parser) != 0) {
        return -1;
    }

    if (expr_match_punct(parser, "?")) {
        ExprParser whole = condition;
        char result[128];
        expr_value_type(&whole, result, 1);
        char false_label[32];
        char end_label[32];
        char asm_label[128];
        ExprParser branch_type_parser = *parser;
        char branch_type[128];
        const char *branch_base;
        int object_conditional;

        branch_type[0] = '\0';
        expr_infer_result_type(&branch_type_parser, branch_type, sizeof(branch_type));
        branch_base = skip_spaces(branch_type);
        object_conditional = (starts_with(branch_base, "struct:") || starts_with(branch_base, "union:")) &&
                             !text_contains(branch_base, "*") && !text_contains(branch_base, "[");
        expr_make_logic_label(parser->state, "cond_false", false_label, sizeof(false_label));
        expr_make_logic_label(parser->state, "cond_end", end_label, sizeof(end_label));
        if (compare_operand_zero(&condition, 0) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b.eq" : "je");
        if (emit_jump_to_label(parser->state, asm_label, false_label) != 0 ||
            conditional_arm(parser, object_conditional, result) != 0) {
            return -1;
        }
        rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(parser->state) ? "b" : "jmp");
        if (emit_jump_to_label(parser->state, asm_label, end_label) != 0 ||
            expr_expect_punct(parser, ":") != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), false_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0 ||
            conditional_arm(parser, object_conditional, result) != 0) {
            return -1;
        }
        write_label_name(parser->state, asm_label, sizeof(asm_label), end_label);
        rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
        if (emit_line(parser->state, asm_label) != 0) {
            return -1;
        }
    }

    return 0;
}

static int expr_assignment_operator(ExprParser snapshot, char *op, size_t op_size) {
    int depth = 0;

    while (snapshot.current.kind != EXPR_TOKEN_EOF) {
        if (snapshot.current.kind == EXPR_TOKEN_PUNCT) {
            if (names_equal(snapshot.current.text, "(") || names_equal(snapshot.current.text, "[") ||
                names_equal(snapshot.current.text, "{")) {
                depth += 1;
            } else if (names_equal(snapshot.current.text, ")") || names_equal(snapshot.current.text, "]") ||
                       names_equal(snapshot.current.text, "}")) {
                if (depth == 0) {
                    break;
                }
                depth -= 1;
            } else if (depth == 0 && expr_is_assignment_operator_text(snapshot.current.text)) {
                rt_copy_string(op, op_size, snapshot.current.text);
                return 1;
            } else if (depth == 0 && expr_is_assignment_stop_text(snapshot.current.text)) {
                break;
            }
        }
        expr_next(&snapshot);
    }

    return 0;
}

int expr_parse_lvalue_address(ExprParser *parser, int *byte_sized) {
    *byte_sized = 0;

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(") &&
        expr_looks_like_compound_literal(parser)) {
        return expr_parse_compound_literal(parser, 1, byte_sized);
    }

    if (expr_looks_like_cast(parser)) {
        char cast_base_type[128];
        int cast_is_pointer = 0;
        cast_base_type[0] = '\0';
        expr_next(parser);
        if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
            char probe[128];
            size_t tlen = rt_strlen(parser->current.text);
            if (tlen + 8 < sizeof(probe)) {
                rt_copy_string(probe, sizeof(probe), "struct:");
                rt_copy_string(probe + 7, sizeof(probe) - 7, parser->current.text);
                if (lookup_aggregate_size(parser->state, probe) > 0) {
                    rt_copy_string(cast_base_type, sizeof(cast_base_type), probe);
                }
            }
        }
        while (parser->current.kind != EXPR_TOKEN_EOF &&
               !(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, ")"))) {
            if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "*")) {
                cast_is_pointer = 1;
            }
            expr_next(parser);
        }
        if (cast_base_type[0] != '\0' && cast_is_pointer) {
            size_t blen = rt_strlen(cast_base_type);
            if (blen + 1 < sizeof(cast_base_type)) {
                cast_base_type[blen] = '*';
                cast_base_type[blen + 1] = '\0';
            }
        }
        if (expr_expect_punct(parser, ")") != 0 || expr_parse_unary(parser) != 0) {
            return -1;
        }
        return expr_parse_lvalue_suffixes(parser, byte_sized, 0, 0,
                                          cast_base_type[0] != '\0' ? cast_base_type : 0);
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
        IrOperand *close = parser->operand->match;
        expr_next(parser);
        ExprParser grouped_type_parser = *parser;
        char grouped_type[128];
        char grouped_base_type[128];

        grouped_type[0] = '\0';
        grouped_base_type[0] = '\0';
        expr_infer_result_type(&grouped_type_parser, grouped_type, sizeof(grouped_type));
        /* A grouped pointer used as a postfix base is already a value,
           not the address of a slot containing another pointer. */
        if (close && close->next && close->next->token.kind == EXPR_TOKEN_PUNCT &&
            expr_is_index_or_arrow_text(close->next->token.text) && type_is_pointer_like(grouped_type)) {
            if (expr_parse_expression(parser) || expr_expect_punct(parser, ")")) return -1;
            return expr_parse_lvalue_suffixes(parser, byte_sized, 0, 0, grouped_type);
        }
        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "&")) {
            const char *inner_type = 0;

            expr_next(parser);
            if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
                inner_type = lookup_name_type_text(parser->state, parser->current.text);
                if (inner_type != 0 && inner_type[0] != '\0') {
                    rt_copy_string(grouped_base_type, sizeof(grouped_base_type), inner_type);
                }
            }
            if (expr_parse_lvalue_address(parser, byte_sized) != 0 || expr_expect_punct(parser, ")") != 0) {
                return -1;
            }
            if (grouped_base_type[0] == '\0' && grouped_type[0] != '\0') {
                copy_dereferenced_type(grouped_type, grouped_base_type, sizeof(grouped_base_type));
            }
            return expr_parse_lvalue_suffixes(parser,
                                              byte_sized,
                                              0,
                                              0,
                                              grouped_base_type[0] != '\0' ? grouped_base_type : 0);
        }
        if (expr_parse_lvalue_address(parser, byte_sized) != 0 || expr_expect_punct(parser, ")") != 0) {
            return -1;
        }
        return expr_parse_lvalue_suffixes(parser,
                                          byte_sized,
                                          0,
                                          1,
                                          grouped_type[0] != '\0' ? grouped_type : 0);
    }

    if (expr_match_punct(parser, "*")) {
        *byte_sized = expr_operand_prefers_byte_load(parser);
        if (expr_parse_unary(parser) != 0) {
            return -1;
        }
        return 0;
    }

    if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
        char name[COMPILER_IR_NAME_CAPACITY];
        int word_index;

        rt_copy_string(name, sizeof(name), parser->current.text);
        expr_next(parser);
        word_index = name_prefers_word_index(parser->state, name);
        *byte_sized = type_access_size(lookup_name_type_text(parser->state, name), word_index);

        if (backend_is_aarch64(parser->state) && parser->current.kind == EXPR_TOKEN_PUNCT &&
            expr_is_index_or_arrow_text(parser->current.text)) {
            int handled = arm_cached_access(parser, name, byte_sized);
            if (handled) return handled < 0 ? -1 : 0;
        }

        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "[")) {
            char element_type[128];
            int handled = expr_try_cached_identifier_index(parser,
                                                           name,
                                                           lookup_name_type_text(parser->state, name),
                                                           word_index,
                                                           element_type,
                                                           sizeof(element_type));
            if (handled < 0) {
                return -1;
            }
            if (handled > 0) {
                *byte_sized = type_access_size(element_type, 0);
                return expr_parse_lvalue_suffixes(parser,
                                                  byte_sized,
                                                  0,
                                                  1,
                                                  element_type);
            }
        }

        {
            int current_is_address = 1;

            if (parser->current.kind == EXPR_TOKEN_PUNCT &&
            (names_equal(parser->current.text, "[") || names_equal(parser->current.text, "->"))) {
                if (emit_load_name(parser->state, name) != 0) {
                    return -1;
                }
                current_is_address = 0;
            } else if (emit_address_of_name(parser->state, name) != 0) {
                return -1;
            }

            return expr_parse_lvalue_suffixes(parser,
                                              byte_sized,
                                              word_index,
                                              current_is_address,
                                              lookup_name_type_text(parser->state, name));
        }
    }

    backend_set_error(parser->state->backend, "unsupported assignment target in backend");
    return -1;
}

static int normalize_assignment_result(BackendState *state, int width) {
    int arm = backend_is_aarch64(state);
    if (arm && (width == 1 || width == -1 || width == 2 || width == -2 || width == 4 || width == -4)) {
        ArmOp op = width == 1 ? A64_UXTB : width == -1 ? A64_SXTB : width == 2 ? A64_UXTH :
                   width == -2 ? A64_SXTH : width == 4 ? A64_UXTW : A64_SXTW;
        return arm_regs(state, op, width < 0 || width == 4, 0, 0, 0, 0);
    }
    if (width == 1) return emit_instruction(state, "movzbl %al, %eax");
    if (width == -1) return emit_instruction(state, "movsbq %al, %rax");
    if (width == 2) return emit_instruction(state, "movzwl %ax, %eax");
    if (width == -2) return emit_instruction(state, "movswq %ax, %rax");
    if (width == 4) return emit_instruction(state, "movl %eax, %eax");
    if (width == -4) return emit_instruction(state, "movslq %eax, %rax");
    return 0;
}

static int assignment_value(ExprParser *parser, const char *op, const char *target) {
    BackendState *state = parser->state;
    ExprParser probe = *parser;
    char source[128];
    expr_value_type(&probe, source, 1);
    if (names_equal(op, "=")) {
        if (expr_parse_assignment(parser)) return -1;
        return convert_scalar(state, source, target);
    }
    int floating = type_is_double_scalar(target) || type_is_double_scalar(source);
    if (floating && convert_scalar(state, target, "double")) return -1;
    if (emit_push_value(state) || expr_parse_assignment(parser)) return -1;
    if (floating) {
        if (convert_scalar(state, source, "double") ||
            emit_double_binary_op(state, expr_binary_op_for_assignment(op))) return -1;
        return convert_scalar(state, "double", target);
    }
    if ((op[0] == '+' || op[0] == '-') && emit_scale_current_value(state, update_step(state, target))) return -1;
    if (emit_binary_op_mode(state, expr_binary_op_for_assignment(op), type_is_unsigned_like(target), 0)) return -1;
    return names_equal(target, "_Bool") ? convert_scalar(state, "int", target) : 0;
}

int expr_parse_assignment(ExprParser *parser) {
    char op[4];
    ExprParser snapshot = *parser;
    ExprParser lhs_type_snapshot = *parser;
    char lhs_type[128];

    expr_infer_result_type(&lhs_type_snapshot, lhs_type, sizeof(lhs_type));

    {
        char name[COMPILER_IR_NAME_CAPACITY];
        ExprParser direct_snapshot = snapshot;
        int direct_assignment = 0;

        name[0] = '\0';
        if (direct_snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
            rt_copy_string(name, sizeof(name), direct_snapshot.current.text);
            expr_next(&direct_snapshot);
        } else if (direct_snapshot.current.kind == EXPR_TOKEN_PUNCT &&
                   names_equal(direct_snapshot.current.text, "(")) {
            expr_next(&direct_snapshot);
            if (direct_snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
                rt_copy_string(name, sizeof(name), direct_snapshot.current.text);
                expr_next(&direct_snapshot);
                if (direct_snapshot.current.kind == EXPR_TOKEN_PUNCT &&
                    names_equal(direct_snapshot.current.text, ")")) {
                    expr_next(&direct_snapshot);
                } else {
                    name[0] = '\0';
                }
            }
        }
        if (name[0] != '\0' &&
            direct_snapshot.current.kind == EXPR_TOKEN_PUNCT &&
            expr_is_assignment_operator_text(direct_snapshot.current.text)) {
            direct_assignment = 1;
            rt_copy_string(op, sizeof(op), direct_snapshot.current.text);
        }

        if (direct_assignment) {
            *parser = direct_snapshot;
            expr_next(parser);

            if (names_equal(op, "=")) {
                ExprParser rhs_snapshot = *parser;

                if (rhs_snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
                    char function_name[COMPILER_IR_NAME_CAPACITY];
                    rt_copy_string(function_name, sizeof(function_name), rhs_snapshot.current.text);
                    expr_next(&rhs_snapshot);
                    if (rhs_snapshot.current.kind == EXPR_TOKEN_PUNCT &&
                        names_equal(rhs_snapshot.current.text, "(") &&
                        function_returns_object(parser->state, function_name)) {
                        expr_next(parser);
                        return emit_named_call(parser, function_name, name);
                    }
                }

                int word_index = 0;
                int local_index = find_local(parser->state, name);
                int global_index = find_global(parser->state, name);
                int target_pointer_depth = 0;
                const char *target_type = lookup_name_type_text(parser->state, name);
                const char *target_base = skip_spaces(target_type);
                int target_is_object;

                if (local_index >= 0) {
                    target_pointer_depth = parser->state->locals[local_index].pointer_depth;
                } else if (global_index >= 0) {
                    target_pointer_depth = parser->state->globals[global_index].pointer_depth;
                }
                target_is_object = target_pointer_depth == 0 &&
                                       target_base[0] != '\0' &&
                                       !text_contains(target_base, "*") &&
                                       (text_contains(target_base, "[") ||
                                        starts_with(target_base, "struct:") ||
                                        starts_with(target_base, "union:"));
                if (lookup_array_storage(parser->state, name, &word_index) || target_is_object) {
                    int rhs_byte_sized = 0;
                    if (expr_may_be_object_lvalue_source(parser)) {
                        if (expr_parse_lvalue_address(parser, &rhs_byte_sized) != 0) {
                            return -1;
                        }
                    } else if (expr_parse_assignment(parser) != 0) {
                        return -1;
                    }
                    return emit_copy_object_to_name(parser->state, name);
                }
            }

            const char *target_type = lookup_name_type_text(parser->state, name);
            if (!names_equal(op, "=") && emit_load_name(parser->state, name)) return -1;
            if (assignment_value(parser, op, target_type)) return -1;

            /* An array parameter retains its dimensions for indexing but
               assignment changes the adjusted pointer, not an element. */
            if (!text_contains(target_type, "[") && !text_contains(target_type, "*") &&
                normalize_assignment_result(parser->state, type_access_size(target_type, 1)))
                return -1;
            return emit_store_name(parser->state, name);
        }
    }

    if (expr_assignment_operator(snapshot, op, sizeof(op))) {
        int byte_sized = 0;
        int target_is_object = lhs_type[0] != '\0' &&
                               !text_contains(lhs_type, "*") &&
                               (text_contains(lhs_type, "[") ||
                                starts_with(skip_spaces(lhs_type), "struct:") ||
                                starts_with(skip_spaces(lhs_type), "union:"));
        int target_bytes = target_is_object ? (int)type_storage_bytes_text(parser->state, lhs_type) : 0;

        if (expr_parse_lvalue_address(parser, &byte_sized) != 0) {
            return -1;
        }
        if (parser->current.kind != EXPR_TOKEN_PUNCT || !names_equal(parser->current.text, op)) {
            backend_set_error(parser->state->backend, "unsupported expression syntax in backend");
            return -1;
        }
        expr_next(parser);
        if (emit_push_value(parser->state) != 0) {
            return -1;
        }

        if (!names_equal(op, "=")) {
            if (emit_load_from_address_register(parser->state, backend_is_aarch64(parser->state) ? "x0" : "%rax", byte_sized) != 0) {
                return -1;
            }
        }

        if (target_is_object && byte_sized == 0 && names_equal(op, "=")) {
            int rhs_byte_sized = 0;
            ExprParser object_rhs_snapshot = *parser;

            if (object_rhs_snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
                char function_name[COMPILER_IR_NAME_CAPACITY];
                rt_copy_string(function_name, sizeof(function_name), object_rhs_snapshot.current.text);
                expr_next(&object_rhs_snapshot);
                if (object_rhs_snapshot.current.kind == EXPR_TOKEN_PUNCT &&
                    names_equal(object_rhs_snapshot.current.text, "(") &&
                    function_returns_object(parser->state, function_name)) {
                    expr_next(parser);
                    return emit_named_object_call_to_pushed_address(parser, function_name);
                }
            }

            if (expr_may_be_object_lvalue_source(parser)) {
                if (expr_parse_lvalue_address(parser, &rhs_byte_sized) != 0) {
                    return -1;
                }
            } else if (expr_parse_assignment(parser) != 0) {
                return -1;
            }
            return emit_copy_object_to_pushed_address(parser->state,
                                                      target_bytes > 0 ? target_bytes : backend_stack_slot_size(parser->state));
        }

        if (assignment_value(parser, op, lhs_type)) return -1;
        if (normalize_assignment_result(parser->state, byte_sized)) return -1;
        return emit_pop_address_and_store(parser->state, byte_sized);
    }

    return expr_parse_conditional(parser);
}

static int expr_parse_expression(ExprParser *parser) {
    if (expr_parse_assignment(parser) != 0) {
        return -1;
    }

    while (expr_match_punct(parser, ",")) {
        if (expr_parse_assignment(parser) != 0) {
            return -1;
        }
    }

    return 0;
}

int emit_expression(BackendState *state, const char *expr) {
    ExprParser parser;

    expr_begin(&parser, state, expr);
    if (expr_parse_expression(&parser) != 0) {
        if (starts_with(state->backend->error_message, "unsupported ")) {
            char message[256];
            size_t used = 0;
            size_t i = 0;
            rt_copy_string(message, sizeof(message), state->backend->error_message);
            used = rt_strlen(message);
            rt_copy_string(message + used, sizeof(message) - used, " near `");
            used = rt_strlen(message);
            while (expr[i] != '\0' && expr[i] != '\n' && used + 4 < sizeof(message)) {
                message[used++] = expr[i++];
            }
            if (expr[i] != '\0' && used + 4 < sizeof(message)) {
                message[used++] = '.';
                message[used++] = '.';
                message[used++] = '.';
            }
            message[used++] = '`';
            message[used] = '\0';
            backend_set_error(state->backend, message);
        }
        return -1;
    }
    return 0;
}

static int u128_name_is_scalar(BackendState *state, const char *name) {
    const char *type = skip_spaces(lookup_name_type_text(state, name));

    return type[0] != '\0' && text_contains(type, "__int128") && !text_contains(type, "*") &&
           !text_contains(type, "[");
}

static int u128_parser_mentions_value(ExprParser *parser) {
    ExprParser snapshot = *parser;

    while (snapshot.current.kind != EXPR_TOKEN_EOF) {
        if (snapshot.current.kind == EXPR_TOKEN_IDENTIFIER) {
            if (names_equal(snapshot.current.text, "__int128") ||
                u128_name_is_scalar(snapshot.state, snapshot.current.text)) {
                return 1;
            }
        }
        expr_next(&snapshot);
    }
    return 0;
}

static int u128_expr_mentions_value(BackendState *state, const char *expr) {
    ExprParser parser;

    expr_begin(&parser, state, expr);
    return u128_parser_mentions_value(&parser);
}

static int emit_u128_load_name(BackendState *state, const char *name) {
    if (!u128_name_is_scalar(state, name)) {
        return -1;
    }
    backend_invalidate_block_cache(state);
    if (backend_is_aarch64(state))
        return emit_address_of_name(state, name) || arm_pair(state, 0, 0, 1, 0, 0, A64_OFFSET) ? -1 : 0;
    return emit_address_of_name(state, name) == 0 &&
           emit_instruction(state, "movq %rax, %rcx") == 0 &&
           emit_instruction(state, "movq (%rcx), %rax") == 0 &&
           emit_instruction(state, "movq 8(%rcx), %rdx") == 0 ? 0 : -1;
}

static int emit_u128_store_name(BackendState *state, const char *name) {
    if (!u128_name_is_scalar(state, name)) {
        return -1;
    }
    backend_invalidate_block_cache_name(state, name);
    if (backend_is_aarch64(state))
        return arm_pair(state, 1, 0, 1, ARM_SP, -16, A64_PRE_INDEX) ||
               emit_address_of_name(state, name) ||
               arm_pair(state, 0, 2, 3, ARM_SP, 16, A64_POST_INDEX) ||
               arm_pair(state, 1, 2, 3, 0, 0, A64_OFFSET) ? -1 : 0;
    return emit_instruction(state, "pushq %rdx") == 0 &&
           emit_instruction(state, "pushq %rax") == 0 &&
           emit_address_of_name(state, name) == 0 &&
           emit_instruction(state, "movq %rax, %rcx") == 0 &&
           emit_instruction(state, "popq %rax") == 0 &&
           emit_instruction(state, "popq %rdx") == 0 &&
           emit_instruction(state, "movq %rax, (%rcx)") == 0 &&
           emit_instruction(state, "movq %rdx, 8(%rcx)") == 0 ? 0 : -1;
}

static int emit_u128_zero_extend_rax(BackendState *state) {
    return backend_is_aarch64(state) ? arm_constant(state, 1, 0) : emit_instruction(state, "xor %edx, %edx");
}

static int emit_u128_extend(BackendState *state, int uns) {
    if (uns) return emit_u128_zero_extend_rax(state);
    return backend_is_aarch64(state) ? arm_immediate(state, A64_ASR, 1, 1, 0, 63) : emit_instruction(state, "cqto");
}

static int emit_u128_push(BackendState *state) {
    if (backend_is_aarch64(state)) return arm_pair(state, 1, 0, 1, ARM_SP, -16, A64_PRE_INDEX);
    return emit_instruction(state, "pushq %rdx") == 0 &&
           emit_instruction(state, "pushq %rax") == 0 ? 0 : -1;
}

static int emit_u128_pop_lhs(BackendState *state) {
    if (backend_is_aarch64(state)) return arm_pair(state, 0, 2, 3, ARM_SP, 16, A64_POST_INDEX);
    return emit_instruction(state, "popq %r10") == 0 &&
           emit_instruction(state, "popq %r11") == 0 ? 0 : -1;
}

static int emit_u128_add_lhs(BackendState *state) {
    if (backend_is_aarch64(state))
        return emit_u128_pop_lhs(state) || arm_regs(state, A64_ADDS, 1, 0, 2, 0, 0) ||
               arm_regs(state, A64_ADC, 1, 1, 3, 1, 0) ? -1 : 0;
    return emit_u128_pop_lhs(state) == 0 &&
           emit_instruction(state, "addq %r10, %rax") == 0 &&
           emit_instruction(state, "adcq %r11, %rdx") == 0 ? 0 : -1;
}

static int emit_u128_sub_from_lhs(BackendState *state) {
    if (backend_is_aarch64(state))
        return emit_u128_pop_lhs(state) || arm_regs(state, A64_SUBS, 1, 0, 2, 0, 0) ||
               arm_regs(state, A64_SBC, 1, 1, 3, 1, 0) ? -1 : 0;
    return emit_instruction(state, "movq %rax, %r8") == 0 &&
           emit_instruction(state, "movq %rdx, %r9") == 0 &&
           emit_u128_pop_lhs(state) == 0 &&
           emit_instruction(state, "movq %r10, %rax") == 0 &&
           emit_instruction(state, "movq %r11, %rdx") == 0 &&
           emit_instruction(state, "subq %r8, %rax") == 0 &&
           emit_instruction(state, "sbbq %r9, %rdx") == 0 ? 0 : -1;
}

static int emit_u128_and_lhs(BackendState *state) {
    if (backend_is_aarch64(state))
        return emit_u128_pop_lhs(state) || arm_regs(state, A64_AND, 1, 0, 2, 0, 0) ||
               arm_regs(state, A64_AND, 1, 1, 3, 1, 0) ? -1 : 0;
    return emit_u128_pop_lhs(state) == 0 &&
           emit_instruction(state, "andq %r10, %rax") == 0 &&
           emit_instruction(state, "andq %r11, %rdx") == 0 ? 0 : -1;
}

static int emit_u128_mul_lhs(BackendState *state) {
    if (backend_is_aarch64(state))
        return emit_u128_pop_lhs(state) || arm_regs(state, A64_UMULH, 1, 4, 0, 2, 0) ||
               arm_regs(state, A64_MADD, 1, 4, 1, 2, 4) ||
               arm_regs(state, A64_MADD, 1, 1, 0, 3, 4) ||
               arm_regs(state, A64_MUL, 1, 0, 0, 2, 0) ? -1 : 0;
    return emit_instruction(state, "movq %rax, %r8") == 0 &&
           emit_instruction(state, "movq %rdx, %r9") == 0 &&
           emit_u128_pop_lhs(state) == 0 &&
           emit_instruction(state, "movq %r10, %rax") == 0 &&
           emit_instruction(state, "mulq %r8") == 0 &&
           emit_instruction(state, "movq %rdx, %rcx") == 0 &&
           emit_instruction(state, "movq %r10, %rdx") == 0 &&
           emit_instruction(state, "imulq %r9, %rdx") == 0 &&
           emit_instruction(state, "addq %rdx, %rcx") == 0 &&
           emit_instruction(state, "movq %r11, %rdx") == 0 &&
           emit_instruction(state, "imulq %r8, %rdx") == 0 &&
           emit_instruction(state, "addq %rdx, %rcx") == 0 &&
           emit_instruction(state, "movq %rcx, %rdx") == 0 ? 0 : -1;
}

static int emit_u128_shift_right_immediate(BackendState *state, unsigned int amount) {
    char line[64];
    char digits[32];

    if (amount == 0U) {
        return 0;
    }
    if (amount >= 128U) {
        return emit_instruction(state, "xor %eax, %eax") == 0 &&
               emit_instruction(state, "xor %edx, %edx") == 0 ? 0 : -1;
    }
    if (amount >= 64U) {
        rt_unsigned_to_string((unsigned long long)(amount - 64U), digits, sizeof(digits));
        rt_copy_string(line, sizeof(line), "shrq $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rdx");
        return emit_instruction(state, line) == 0 &&
               emit_instruction(state, "movq %rdx, %rax") == 0 &&
               emit_instruction(state, "xor %edx, %edx") == 0 ? 0 : -1;
    }

    rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
    rt_copy_string(line, sizeof(line), "shrdq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rdx, %rax");
    if (emit_instruction(state, line) != 0) {
        return -1;
    }
    rt_copy_string(line, sizeof(line), "shrq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rdx");
    return emit_instruction(state, line);
}

static int emit_u128_shift_left_immediate(BackendState *state, unsigned int amount) {
    char line[64];
    char digits[32];

    if (amount == 0U) {
        return 0;
    }
    if (amount >= 128U) {
        return emit_instruction(state, "xor %eax, %eax") == 0 &&
               emit_instruction(state, "xor %edx, %edx") == 0 ? 0 : -1;
    }
    if (amount >= 64U) {
        rt_unsigned_to_string((unsigned long long)(amount - 64U), digits, sizeof(digits));
        rt_copy_string(line, sizeof(line), "shlq $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
        return emit_instruction(state, line) == 0 &&
               emit_instruction(state, "movq %rax, %rdx") == 0 &&
               emit_instruction(state, "xor %eax, %eax") == 0 ? 0 : -1;
    }

    rt_unsigned_to_string((unsigned long long)amount, digits, sizeof(digits));
    rt_copy_string(line, sizeof(line), "shldq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax, %rdx");
    if (emit_instruction(state, line) != 0) {
        return -1;
    }
    rt_copy_string(line, sizeof(line), "shlq $");
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
    return emit_instruction(state, line);
}

static int u128_parse_shift_amount(ExprParser *parser, unsigned int *amount_out) {
    if (parser->current.kind != EXPR_TOKEN_NUMBER && parser->current.kind != EXPR_TOKEN_CHAR) {
        backend_set_error(parser->state->backend, "unsupported __int128 shift count in backend");
        return -1;
    }
    if (parser->current.number_value < 0) {
        return -1;
    }
    *amount_out = (unsigned int)parser->current.number_value;
    expr_next(parser);
    return 0;
}

static int u128_parse_primary(ExprParser *parser) {
    if (parser->current.kind == EXPR_TOKEN_NUMBER || parser->current.kind == EXPR_TOKEN_CHAR) {
        if (emit_load_immediate(parser->state, parser->current.number_value) != 0 ||
            emit_u128_zero_extend_rax(parser->state) != 0) {
            return -1;
        }
        expr_next(parser);
        return 0;
    }

    if (parser->current.kind == EXPR_TOKEN_IDENTIFIER) {
        ExprParser snapshot = *parser;
        char name[COMPILER_IR_NAME_CAPACITY];

        rt_copy_string(name, sizeof(name), parser->current.text);
        expr_next(&snapshot);
        if (u128_name_is_scalar(parser->state, name) &&
            !(snapshot.current.kind == EXPR_TOKEN_PUNCT &&
              (names_equal(snapshot.current.text, "[") ||
               names_equal(snapshot.current.text, ".") ||
               names_equal(snapshot.current.text, "->") ||
               names_equal(snapshot.current.text, "(")))) {
            *parser = snapshot;
            return emit_u128_load_name(parser->state, name);
        }

        int uns = expr_snapshot_looks_unsigned(parser);
        if (expr_parse_unary(parser)) return -1;
        return emit_u128_extend(parser->state, uns);
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "(")) {
        ExprParser cast_snapshot = *parser;
        int is_cast = expr_looks_like_cast(&cast_snapshot);
        int saw_int128 = 0;

        if (is_cast) {
            int depth = 0;
            expr_next(parser);
            depth = 1;
            while (parser->current.kind != EXPR_TOKEN_EOF && depth > 0) {
                if (parser->current.kind == EXPR_TOKEN_IDENTIFIER &&
                    names_equal(parser->current.text, "__int128")) {
                    saw_int128 = 1;
                } else if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                           names_equal(parser->current.text, "(")) {
                    depth += 1;
                } else if (parser->current.kind == EXPR_TOKEN_PUNCT &&
                           names_equal(parser->current.text, ")")) {
                    depth -= 1;
                    if (depth == 0) {
                        expr_next(parser);
                        break;
                    }
                }
                if (depth > 0) {
                    expr_next(parser);
                }
            }
            if (depth == 0 && saw_int128 && !u128_parser_mentions_value(parser)) {
                int operand_unsigned = expr_snapshot_looks_unsigned(parser);

                if (expr_parse_unary(parser) != 0) {
                    return -1;
                }
                return emit_u128_extend(parser->state, operand_unsigned);
            }
            if (depth != 0 || u128_parse_primary(parser) != 0) {
                return -1;
            }
            return saw_int128 ? 0 : emit_u128_zero_extend_rax(parser->state);
        }

        if (!u128_parser_mentions_value(parser)) {
            int operand_unsigned = expr_snapshot_looks_unsigned(parser);

            if (expr_parse_unary(parser) != 0) {
                return -1;
            }
            return emit_u128_extend(parser->state, operand_unsigned);
        }

        expr_next(parser);
        if (u128_parse_assignment(parser) != 0 || expr_expect_punct(parser, ")") != 0) {
            return -1;
        }
        return 0;
    }

    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "-")) {
        expr_next(parser);
        if (u128_parse_primary(parser) != 0) {
            return -1;
        }
        if (backend_is_aarch64(parser->state))
            return arm_regs(parser->state, A64_NEGS, 1, 0, 0, 0, 0) ||
                   arm_regs(parser->state, A64_NGC, 1, 1, 1, 0, 0) ? -1 : 0;
        return emit_instruction(parser->state, "negq %rax") == 0 &&
               emit_instruction(parser->state, "adcq $0, %rdx") == 0 &&
               emit_instruction(parser->state, "negq %rdx") == 0 ? 0 : -1;
    }

    return expr_parse_unary(parser) == 0 && emit_u128_zero_extend_rax(parser->state) == 0 ? 0 : -1;
}

static int u128_parse_multiplicative(ExprParser *parser) {
    if (u128_parse_primary(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "*") ||
            names_equal(parser->current.text, "/") ||
            names_equal(parser->current.text, "%"))) {
        char op[4];

        rt_copy_string(op, sizeof(op), parser->current.text);
        if (!names_equal(op, "*")) {
            backend_set_error(parser->state->backend, "unsupported __int128 binary operation in backend");
            return -1;
        }
        expr_next(parser);
        if (emit_u128_push(parser->state) != 0 ||
            u128_parse_primary(parser) != 0 ||
            emit_u128_mul_lhs(parser->state) != 0) {
            return -1;
        }
    }
    return 0;
}

static int u128_parse_additive(ExprParser *parser) {
    if (u128_parse_multiplicative(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "+") || names_equal(parser->current.text, "-"))) {
        char op[4];

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        if (emit_u128_push(parser->state) != 0 ||
            u128_parse_multiplicative(parser) != 0) {
            return -1;
        }
        if (names_equal(op, "+")) {
            if (emit_u128_add_lhs(parser->state) != 0) {
                return -1;
            }
        } else if (emit_u128_sub_from_lhs(parser->state) != 0) {
            return -1;
        }
    }
    return 0;
}

static int u128_parse_shift(ExprParser *parser) {
    if (u128_parse_additive(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT &&
           (names_equal(parser->current.text, "<<") || names_equal(parser->current.text, ">>"))) {
        char op[4];
        unsigned int amount = 0;

        rt_copy_string(op, sizeof(op), parser->current.text);
        expr_next(parser);
        if (u128_parse_shift_amount(parser, &amount) != 0) {
            return -1;
        }
        if (backend_is_aarch64(parser->state)) {
            int left = names_equal(op, "<<");
            BackendState *state = parser->state;
            if (amount >= 128U) {
                backend_set_error(state->backend, "invalid __int128 shift count");
                return -1;
            }
            if (!amount) continue;
            ArmOp shift = left ? A64_LSL : A64_LSR;
            int dst = left ? 1 : 0;
            if (amount >= 64U) {
                if (arm_immediate(state, shift, 1, dst, !dst, amount - 64U) ||
                    arm_constant(state, !dst, 0)) return -1;
            } else {
                if (arm_immediate(state, left ? A64_LSR : A64_LSL, 1, 3, !dst, 64U - amount) ||
                    arm_immediate(state, shift, 1, dst, dst, amount) ||
                    arm_regs(state, A64_ORR, 1, dst, dst, 3, 0) ||
                    arm_immediate(state, shift, 1, !dst, !dst, amount)) return -1;
            }
        } else if (names_equal(op, "<<")) {
            if (emit_u128_shift_left_immediate(parser->state, amount) != 0) {
                return -1;
            }
        } else if (emit_u128_shift_right_immediate(parser->state, amount) != 0) {
            return -1;
        }
    }
    return 0;
}

static int u128_parse_bitand(ExprParser *parser) {
    if (u128_parse_shift(parser) != 0) {
        return -1;
    }
    while (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "&")) {
        expr_next(parser);
        if (emit_u128_push(parser->state) != 0 ||
            u128_parse_shift(parser) != 0 ||
            emit_u128_and_lhs(parser->state) != 0) {
            return -1;
        }
    }
    return 0;
}

static int u128_parse_assignment(ExprParser *parser) {
    return u128_parse_bitand(parser);
}

static int u128_parse_comparison(ExprParser *parser, int uns) {
    BackendState *state = parser->state;
    int arm = backend_is_aarch64(state);
    if (u128_parse_assignment(parser)) return -1;
    const char *op = parser->current.text;
    int equality = names_equal(op, "==") || names_equal(op, "!=");
    if (!equality && !names_equal(op, "<") && !names_equal(op, ">") &&
        !names_equal(op, "<=") && !names_equal(op, ">=")) return 0;
    int reverse = names_equal(op, ">") || names_equal(op, "<=");
    int invert = op[1] == '=';
    int equal = op[0] == '=';
    expr_next(parser);
    if (emit_u128_push(state) || u128_parse_assignment(parser) || emit_u128_pop_lhs(state)) return -1;
    if (equality) {
        if (arm) {
            if (arm_regs(state, A64_EOR, 1, 2, 2, 0, 0) || arm_regs(state, A64_EOR, 1, 3, 3, 1, 0) ||
                arm_regs(state, A64_ORR, 1, 2, 2, 3, 0) || arm_immediate(state, A64_CMP, 1, 2, 0, 0)) return -1;
        } else if (emit_instruction(state, "xorq %rax, %r10") || emit_instruction(state, "xorq %rdx, %r11") ||
                   emit_instruction(state, "orq %r11, %r10")) return -1;
        return emit_set_condition(state, equal ? "eq" : "ne");
    }
    if (arm) {
        if (arm_regs(state, A64_CMP, 1, reverse ? 0 : 2, reverse ? 2 : 0, 0, 0) ||
            arm_regs(state, A64_SBCS, 1, 31, reverse ? 1 : 3, reverse ? 3 : 1, 0)) return -1;
        return emit_set_condition(state, uns ? (invert ? "hs" : "lo") : (invert ? "ge" : "lt"));
    }
    if (emit_instruction(state, reverse ? "cmpq %r10, %rax" : "cmpq %rax, %r10") ||
        emit_instruction(state, reverse ? "sbbq %r11, %rdx" : "sbbq %rdx, %r11")) return -1;
    return emit_set_condition(state, uns ? (invert ? "ae" : "b") : (invert ? "ge" : "l"));
}

static int emit_u128_parse_expression(BackendState *state, const char *expr) {
    ExprParser parser;

    backend_invalidate_block_cache(state);
    expr_begin(&parser, state, expr);
    if (u128_parse_assignment(&parser) != 0) {
        return -1;
    }
    if (parser.current.kind != EXPR_TOKEN_EOF) {
        backend_set_error(state->backend, "unsupported __int128 expression syntax in backend");
        return -1;
    }
    return 0;
}

int emit_u128_store_expression(BackendState *state, const char *name, const char *expr) {
    int target_is_u128 = u128_name_is_scalar(state, name);

    if (!target_is_u128 && !u128_expr_mentions_value(state, expr)) {
        return 0;
    }
    if (emit_u128_parse_expression(state, expr) != 0) {
        return -1;
    }
    if (target_is_u128) {
        if (emit_u128_store_name(state, name) != 0) {
            return -1;
        }
    } else if (emit_store_name(state, name) != 0) {
        return -1;
    }
    return 1;
}

static int parse_direct_assignment_prefix(ExprParser *parser, char *name, size_t name_size, char *op, size_t op_size) {
    name[0] = '\0';
    op[0] = '\0';
    if (parser->current.kind != EXPR_TOKEN_IDENTIFIER) {
        return 0;
    }
    rt_copy_string(name, name_size, parser->current.text);
    expr_next(parser);
    if (parser->current.kind != EXPR_TOKEN_PUNCT || !expr_is_assignment_operator_text(parser->current.text)) {
        return 0;
    }
    rt_copy_string(op, op_size, parser->current.text);
    expr_next(parser);
    return 1;
}

int emit_u128_eval_expression(BackendState *state, const char *expr) {
    ExprParser parser;
    char name[COMPILER_IR_NAME_CAPACITY];
    char op[4];

    expr_begin(&parser, state, expr);
    if (!parse_direct_assignment_prefix(&parser, name, sizeof(name), op, sizeof(op))) {
        return 0;
    }
    if (!u128_name_is_scalar(state, name)) {
        if (!names_equal(op, "=") || !u128_parser_mentions_value(&parser)) {
            return 0;
        }
        if (u128_parse_assignment(&parser) != 0) {
            return -1;
        }
        if (parser.current.kind != EXPR_TOKEN_EOF) {
            backend_set_error(state->backend, "unsupported __int128 assignment syntax in backend");
            return -1;
        }
        if (emit_store_name(state, name) != 0) {
            return -1;
        }
        return 1;
    }

    if (names_equal(op, "=")) {
        if (u128_parse_assignment(&parser) != 0) {
            return -1;
        }
    } else {
        if (emit_u128_load_name(state, name) != 0 ||
            emit_u128_push(state) != 0 ||
            u128_parse_assignment(&parser) != 0) {
            return -1;
        }
        if (names_equal(op, "+=")) {
            if (emit_u128_add_lhs(state) != 0) {
                return -1;
            }
        } else if (names_equal(op, "-=")) {
            if (emit_u128_sub_from_lhs(state) != 0) {
                return -1;
            }
        } else if (names_equal(op, "&=")) {
            if (emit_u128_and_lhs(state) != 0) {
                return -1;
            }
        } else if (names_equal(op, "*=")) {
            if (emit_u128_mul_lhs(state) != 0) {
                return -1;
            }
        } else {
            backend_set_error(state->backend, "unsupported __int128 assignment operation in backend");
            return -1;
        }
    }
    if (parser.current.kind != EXPR_TOKEN_EOF) {
        backend_set_error(state->backend, "unsupported __int128 assignment syntax in backend");
        return -1;
    }
    if (emit_u128_store_name(state, name) != 0) {
        return -1;
    }
    return 1;
}

int emit_expression_range(BackendState *state, IrRange range) {
    ExprParser parser;
    expr_begin_range(&parser, state, range);
    if (expr_parse_expression(&parser)) return -1;
    if (parser.current.kind != EXPR_TOKEN_EOF) {
        backend_set_error_with_line(state->backend, "unexpected token in branch expression", parser.current.text);
        return -1;
    }
    return 0;
}

static int emit_array_element_address(BackendState *state,
                                      const char *name,
                                      int element_scale,
                                      unsigned long long index) {
    if (emit_address_of_name(state, name) != 0) {
        return -1;
    }
    if (emit_push_value(state) != 0) {
        return -1;
    }
    if (emit_load_immediate(state, (long long)index) != 0) {
        return -1;
    }
    if (emit_index_address(state, element_scale) != 0) {
        return -1;
    }
    return emit_push_value(state);
}

static unsigned long long initializer_array_length_limit(const char *type_text, int element_scale) {
    const char *open = type_text != 0 ? type_text : "";
    unsigned long long length = 0ULL;

    while (*open != '\0' && *open != '[') {
        open += 1;
    }
    if (*open == '[') {
        open += 1;
        while (*open >= '0' && *open <= '9') {
            length = length * 10ULL + (unsigned long long)(*open - '0');
            open += 1;
        }
    }
    if (length == 0ULL) {
        int scale = element_scale > 0 ? element_scale : 1;
        return (unsigned long long)BACKEND_ARRAY_STACK_BYTES / (unsigned long long)scale;
    }
    return length;
}

static int emit_offset_address(BackendState *state, const char *name, int offset_bytes) {
    if (emit_address_of_name(state, name)) return -1;
    return emit_member_offset(state, offset_bytes);
}

static int zero_at_offset(BackendState *state, const char *name, int offset, int bytes) {
    if (bytes > 0 && (backend_is_aarch64(state) || bytes > 8) &&
        !compiler_ir_mentions_volatile(state->ir, name)) {
        if (emit_offset_address(state, name, offset)) return -1;
        if (backend_is_aarch64(state)) return arm_bulk(state, bytes, 0, ARM_NO_REG);
        if (emit_instruction(state, "movq %rax, %rdi") ||
            emit_load_immediate_register(state, "%rcx", bytes) ||
            emit_load_immediate(state, 0) || emit_instruction(state, "rep stosb")) return -1;
        backend_invalidate_block_cache(state);
        return 0;
    }
    for (int i = 0; i < bytes;) {
        int left = bytes - i;
        int width = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        if (emit_offset_address(state, name, offset + i) || emit_push_value(state) ||
            emit_load_immediate(state, 0) || emit_pop_address_and_store(state, width)) return -1;
        i += width;
    }
    return 0;
}

static int zero_initializer(BackendState *state, const char *name, int bytes) {
    return zero_at_offset(state, name, 0, bytes);
}

static int consume_zero_initializer(ExprParser *parser) {
    ExprParser probe = *parser;
    if (!expr_match_punct(&probe, "{") || probe.current.kind != EXPR_TOKEN_NUMBER ||
        probe.current.number_is_floating || probe.current.number_value != 0) return 0;
    expr_next(&probe);
    expr_match_punct(&probe, ",");
    if (!expr_match_punct(&probe, "}")) return 0;
    *parser = probe;
    return 1;
}

static int emit_initializer_value_at_offset(ExprParser *parser,
                                            BackendState *state,
                                            const char *name,
                                            int offset_bytes,
                                            const char *type_text) {
    const char *type = skip_spaces(type_text != 0 ? type_text : "");

    /* A repeated designator can override a previous nonzero initializer. */
    if (consume_zero_initializer(parser)) {
        int bytes = (int)backend_type_storage_bytes(state, type);
        if (bytes <= 0) {
            backend_set_error(state->backend, "unknown zero initializer size");
            return -1;
        }
        return zero_at_offset(state, name, offset_bytes, bytes);
    }
    if (!text_contains(type, "[") && !text_contains(type, "*") &&
        (starts_with(type, "struct:") || starts_with(type, "union:"))) {
        if (!expr_match_punct(parser, "{")) {
            if (emit_offset_address(state, name, offset_bytes) || emit_push_value(state) ||
                expr_parse_object_value_address(parser)) return -1;
            return emit_copy_object_to_pushed_address(state, (int)backend_type_storage_bytes(state, type));
        }
        const char *tag = type + (starts_with(type, "struct:") ? 7 : 6);
        size_t index = 0;
        while (parser->current.kind != EXPR_TOKEN_EOF && !names_equal(parser->current.text, "}")) {
            int designated = expr_match_punct(parser, ".");
            if (designated) index = 0;
            while (index < state->aggregate_member_count &&
                   (!names_equal(state->aggregate_members[index].aggregate_name, tag) ||
                    (designated && !names_equal(state->aggregate_members[index].name, parser->current.text)))) ++index;
            if (index == state->aggregate_member_count) {
                backend_set_error(state->backend, "unknown or excess aggregate initializer");
                return -1;
            }
            const BackendAggregateMember *member = &state->aggregate_members[index++];
            if (designated) {
                expr_next(parser);
                if (expr_expect_punct(parser, "=")) return -1;
            }
            if (emit_initializer_value_at_offset(parser, state, name, offset_bytes + member->offset_bytes,
                                                  member->type_text)) return -1;
            if (!expr_match_punct(parser, ",")) break;
        }
        return expr_expect_punct(parser, "}");
    }
    if (text_contains(type, "[")) {
        char element_type[128];
        int element_word_index = should_prefer_word_index(name, type);
        int element_scale = array_index_scale(state, type, element_word_index);
        unsigned long long slot_limit = initializer_array_length_limit(type, element_scale);
        unsigned long long index = 0ULL;

        copy_indexed_result_type(type, element_type, sizeof(element_type));
        if (parser->current.kind == EXPR_TOKEN_STRING && element_scale == 1) {
            size_t i;
            size_t length = parser->current.text_length;
            for (i = 0; i <= length && index < slot_limit; ++i, ++index) {
                if (emit_offset_address(state, name, offset_bytes + (int)(index * (unsigned long long)element_scale)) != 0 ||
                    emit_push_value(state) != 0 ||
                    emit_load_immediate(state, (long long)(unsigned char)parser->current.text[i]) != 0 ||
                    emit_pop_address_and_store(state, 1) != 0) {
                    return -1;
                }
            }
            expr_next(parser);
            return 0;
        }
        if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "{")) {
            expr_next(parser);
            while (parser->current.kind != EXPR_TOKEN_EOF &&
                   !(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "}"))) {
                if (expr_match_punct(parser, "[")) {
                    long long position = parser->current.number_value;
                    if ((parser->current.kind != EXPR_TOKEN_NUMBER && parser->current.kind != EXPR_TOKEN_CHAR &&
                         (parser->current.kind != EXPR_TOKEN_IDENTIFIER ||
                          resolve_static_value(state, parser->current.text, &position))) ||
                        (unsigned long long)position >= slot_limit) {
                        backend_set_error(state->backend, "invalid array initializer designator");
                        return -1;
                    }
                    index = (unsigned long long)position;
                    expr_next(parser);
                    if (expr_expect_punct(parser, "]") || expr_expect_punct(parser, "=")) return -1;
                }
                if (index < slot_limit &&
                    emit_initializer_value_at_offset(parser,
                                                     state,
                                                     name,
                                                     offset_bytes + (int)(index * (unsigned long long)element_scale),
                                                     element_type) != 0) {
                    return -1;
                }
                if (index < slot_limit) {
                    index += 1ULL;
                }
                if (!expr_match_punct(parser, ",")) {
                    break;
                }
            }
            if (!expr_match_punct(parser, "}")) {
                backend_set_error(state->backend, "unsupported primary expression in backend");
                return -1;
            }
            return 0;
        }
    }

    ExprParser probe = *parser;
    char source[128];
    expr_value_type(&probe, source, 1);
    if (emit_offset_address(state, name, offset_bytes) != 0 ||
        emit_push_value(state) != 0 ||
        expr_parse_assignment(parser) != 0 ||
        convert_scalar(state, source, type) ||
        emit_pop_address_and_store(state,
                                   type_access_size(type,
                                                    should_prefer_word_index(name, type))) != 0) {
        return -1;
    }
    return 0;
}

static int emit_flat_initializer_store(ExprParser *parser,
                                       BackendState *state,
                                       const char *name,
                                      int element_scale,
                                      int byte_sized,
                                      unsigned long long *index_inout,
                                      unsigned long long slot_limit) {
    if (parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "{")) {
        expr_next(parser);
        while (parser->current.kind != EXPR_TOKEN_EOF &&
               !(parser->current.kind == EXPR_TOKEN_PUNCT && names_equal(parser->current.text, "}"))) {
            if (emit_flat_initializer_store(parser, state, name, element_scale, byte_sized, index_inout, slot_limit) != 0) {
                return -1;
            }
            if (!expr_match_punct(parser, ",")) {
                break;
            }
        }
        if (!expr_match_punct(parser, "}")) {
            backend_set_error(state->backend, "unsupported primary expression in backend");
            return -1;
        }
        return 0;
    }

    if (*index_inout < slot_limit) {
        if (emit_array_element_address(state, name, element_scale, *index_inout) != 0) {
            return -1;
        }
        if (expr_parse_assignment(parser) != 0) {
            return -1;
        }
        if (emit_pop_address_and_store(state, byte_sized) != 0) {
            return -1;
        }
    } else {
        if (expr_parse_assignment(parser) != 0) {
            return -1;
        }
    }

    *index_inout += 1ULL;
    return 0;
}

static void copy_initializer_aggregate_name(const char *type_text, char *buffer, size_t buffer_size) {
    const char *cursor;
    size_t out = 0;

    if (buffer_size == 0) {
        return;
    }
    buffer[0] = '\0';
    type_text = skip_spaces(type_text != 0 ? type_text : "");
    if (starts_with(type_text, "struct:")) {
        cursor = type_text + 7;
    } else if (starts_with(type_text, "union:")) {
        cursor = type_text + 6;
    } else {
        return;
    }
    while (*cursor != '\0' && *cursor != '[' && *cursor != '*' && *cursor != ' ' && out + 1 < buffer_size) {
        buffer[out++] = *cursor++;
    }
    buffer[out] = '\0';
}

static int emit_named_object_initializer_store(BackendState *state, const char *name, const char *type_text, const char *expr) {
    ExprParser parser;
    char aggregate_name[COMPILER_IR_NAME_CAPACITY];
    size_t i;
    int matched = 0;

    copy_initializer_aggregate_name(type_text, aggregate_name, sizeof(aggregate_name));
    if (aggregate_name[0] == '\0') {
        return -1;
    }

    expr_begin(&parser, state, expr);

    if (parser.current.kind == EXPR_TOKEN_PUNCT && names_equal(parser.current.text, "{")) {
        expr_next(&parser);
    }

    i = 0U;
    while (parser.current.kind != EXPR_TOKEN_EOF && !expr_match_punct(&parser, "}")) {
        int designated = expr_match_punct(&parser, ".");
        if (designated) {
            if (parser.current.kind != EXPR_TOKEN_IDENTIFIER) return -1;
            i = 0U;
        }
        while (i < state->aggregate_member_count &&
               (!names_equal(state->aggregate_members[i].aggregate_name, aggregate_name) ||
                (designated && !names_equal(state->aggregate_members[i].name, parser.current.text)))) {
            ++i;
        }
        if (i == state->aggregate_member_count) return -1;
        if (designated) {
            expr_next(&parser);
            if (!expr_match_punct(&parser, "=")) return -1;
        }
        matched = 1;
        if (emit_initializer_value_at_offset(&parser,
                                             state,
                                             name,
                                             state->aggregate_members[i].offset_bytes,
                                             state->aggregate_members[i].type_text) != 0) {
            return -1;
        }
        ++i;
        if (!expr_match_punct(&parser, ",")) break;
    }

    if (parser.current.kind == EXPR_TOKEN_PUNCT && names_equal(parser.current.text, "}")) {
        expr_next(&parser);
    }

    if (!matched || parser.current.kind != EXPR_TOKEN_EOF) {
        return -1;
    }
    return 0;
}

/* Materialize only side-effect-free integer lists. The pooled bytes are
   never exposed as the address of the mutable destination. */
static int arm_array_template(ExprParser parser, const char *name, int width, int bytes) {
    BackendState *state = parser.state;
    char data[COMPILER_IR_LINE_CAPACITY];
    const char *source = data;
    int length = 0;
    if (width == 1 && parser.current.kind == EXPR_TOKEN_STRING) {
        source = parser.current.text;
        length = (int)parser.current.text_length;
        if (length > bytes) length = bytes;
        expr_next(&parser);
    } else {
        if (!expr_match_punct(&parser, "{")) return 0;
        while (!expr_match_punct(&parser, "}")) {
            if ((parser.current.kind != EXPR_TOKEN_NUMBER && parser.current.kind != EXPR_TOKEN_CHAR) ||
                parser.current.number_is_floating || length + width > bytes ||
                length + width >= COMPILER_IR_LINE_CAPACITY) return 0;
            unsigned long long value = (unsigned long long)parser.current.number_value;
            for (int i = 0; i < width; ++i) data[length++] = (char)(value >> (8 * i));
            expr_next(&parser);
            if (!expr_match_punct(&parser, ",")) {
                if (!expr_match_punct(&parser, "}")) return 0;
                break;
            }
        }
    }
    if (parser.current.kind != EXPR_TOKEN_EOF) return 0;
    while (length && !source[length - 1]) --length;
    if (!length) return zero_initializer(state, name, bytes) ? -1 : 1;
    if (length <= 16) {
        if (emit_address_of_name(state, name)) return -1;
        int offset = 0;
        while (offset < length) {
            int left = bytes - offset;
            int size = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
            unsigned long long value = 0;
            for (int j = 0; j < size && offset + j < length; ++j)
                value |= (unsigned long long)(unsigned char)source[offset + j] << (8 * j);
            if (arm_constant(state, 9, value) || arm_memory(state, 1, size, 9, 0, ARM_NO_REG, offset)) return -1;
            offset += size;
        }
        length = offset;
    } else {
        if (emit_load_string_literal_bytes(state, source, (size_t)length) ||
            arm_regs(state, A64_MOV, 1, 1, 0, 0, 0) || emit_address_of_name(state, name) ||
            arm_bulk(state, length, 0, 1)) return -1;
    }
    if (length < bytes && (emit_offset_address(state, name, length) ||
                           arm_bulk(state, bytes - length, 0, ARM_NO_REG))) return -1;
    return 1;
}

int emit_array_initializer_store(BackendState *state, const char *name, const char *expr) {
    ExprParser parser;
    unsigned long long index = 0;
    unsigned long long slot_limit;
    int word_index = 0;
    int element_scale;
    int byte_sized;
    int local_index = find_local(state, name);
    const char *target_type = lookup_name_type_text(state, name);
    int storage_bytes = (int)type_storage_bytes_text(state, target_type);

    if (storage_bytes <= 0 && local_index >= 0) {
        storage_bytes = state->locals[local_index].stack_bytes;
    }

    if (!lookup_array_storage(state, name, &word_index)) {
        backend_set_error(state->backend, "unsupported assignment target in backend");
        return -1;
    }

    expr_begin(&parser, state, expr);
    element_scale = array_index_scale(state, target_type, word_index);
    byte_sized = (element_scale == 1 || element_scale == 2 || element_scale == 4) ? element_scale : 0;
    if (storage_bytes <= 0) {
        storage_bytes = BACKEND_ARRAY_STACK_BYTES;
    }
    int bulk = backend_is_aarch64(state) && !compiler_ir_mentions_volatile(state->ir, name);
    if (!compiler_ir_mentions_volatile(state->ir, name) &&
        consume_zero_initializer(&parser) && parser.current.kind == EXPR_TOKEN_EOF)
        return zero_initializer(state, name, storage_bytes);
    if (element_scale > 8 || starts_with(target_type, "struct:") || starts_with(target_type, "union:") ||
        text_contains(target_type, "][") || text_contains(expr, "] =") ||
        text_contains(expr, "]=") || starts_with(target_type, "double[") || starts_with(target_type, "_Bool[")) {
        if (zero_initializer(state, name, storage_bytes) ||
            emit_initializer_value_at_offset(&parser, state, name, 0, target_type)) return -1;
        return parser.current.kind == EXPR_TOKEN_EOF ? 0 : -1;
    }
    slot_limit = element_scale > 1 ? ((unsigned long long)storage_bytes / (unsigned long long)element_scale)
                                   : (unsigned long long)storage_bytes;
    if (slot_limit == 0ULL) {
        slot_limit = 1ULL;
    }

    if (bulk) {
        if ((element_scale == 1 || element_scale == 2 || element_scale == 4 || element_scale == 8) &&
            !text_contains(target_type, "*") && !text_contains(target_type, "float") &&
            !text_contains(target_type, "double") && !text_contains(target_type, "_Bool")) {
            int result = arm_array_template(parser, name, element_scale, storage_bytes);
            if (result) return result < 0 ? -1 : 0;
        }
        if (zero_initializer(state, name, storage_bytes)) return -1;
    } else {
        for (index = 0ULL; index < slot_limit; ++index) {
            if (emit_array_element_address(state, name, element_scale, index) != 0 ||
                emit_load_immediate(state, 0) != 0 ||
                emit_pop_address_and_store(state, byte_sized) != 0) return -1;
        }
        index = 0ULL;
    }

    if (parser.current.kind == EXPR_TOKEN_STRING) {
        size_t i;
        size_t length = parser.current.text_length;

        for (i = 0; i <= length && index < slot_limit; ++i) {
            if (emit_array_element_address(state, name, element_scale, index) != 0) {
                return -1;
            }
            if (emit_load_immediate(state, (long long)(unsigned char)parser.current.text[i]) != 0) {
                return -1;
            }
            if (emit_pop_address_and_store(state, byte_sized) != 0) {
                return -1;
            }
            index += 1U;
        }
        expr_next(&parser);
        if (parser.current.kind != EXPR_TOKEN_EOF) {
            backend_set_error(state->backend, "unsupported primary expression in backend");
            return -1;
        }
        return 0;
    }

    {
        char row_type[128];
        const char *row_base;
        unsigned long long row_width;

        copy_indexed_result_type(target_type, row_type, sizeof(row_type));
        row_base = skip_spaces(row_type);
        row_width = initializer_array_length_limit(row_base, 1);
        if (parser.current.kind == EXPR_TOKEN_PUNCT &&
            names_equal(parser.current.text, "{") &&
            starts_with(row_base, "char[") &&
            !text_contains(row_base, "*") &&
            row_width > 0ULL) {
            unsigned long long row = 0ULL;

            expr_next(&parser);
            while (parser.current.kind != EXPR_TOKEN_EOF &&
                   !(parser.current.kind == EXPR_TOKEN_PUNCT && names_equal(parser.current.text, "}"))) {
                if (parser.current.kind == EXPR_TOKEN_STRING) {
                    size_t text_index;
                    size_t length = parser.current.text_length;
                    unsigned long long limit = row_width;

                    if (limit > (unsigned long long)length) {
                        limit = (unsigned long long)length;
                    }
                    if (row < slot_limit) {
                        for (text_index = 0; text_index < (size_t)limit; ++text_index) {
                            int offset = (int)(row * row_width + (unsigned long long)text_index);
                            if (emit_offset_address(state, name, offset) != 0 ||
                                emit_push_value(state) != 0 ||
                                emit_load_immediate(state, (long long)(unsigned char)parser.current.text[text_index]) != 0 ||
                                emit_pop_address_and_store(state, 1) != 0) {
                                return -1;
                            }
                        }
                    }
                    expr_next(&parser);
                    row += 1ULL;
                } else {
                    backend_set_error(state->backend, "unsupported primary expression in backend");
                    return -1;
                }
                if (!expr_match_punct(&parser, ",")) {
                    break;
                }
            }
            if (!expr_match_punct(&parser, "}")) {
                backend_set_error(state->backend, "unsupported primary expression in backend");
                return -1;
            }
            if (parser.current.kind != EXPR_TOKEN_EOF) {
                backend_set_error(state->backend, "unsupported primary expression in backend");
                return -1;
            }
            return 0;
        }
    }

    if (emit_flat_initializer_store(&parser, state, name, element_scale, byte_sized, &index, slot_limit) != 0) {
        return -1;
    }

    if (parser.current.kind != EXPR_TOKEN_EOF) {
        backend_set_error(state->backend, "unsupported primary expression in backend");
        return -1;
    }

    return 0;
}

int emit_object_initializer_store(BackendState *state, const char *name, const char *expr) {
    ExprParser parser;
    const char *object_type = lookup_name_type_text(state, name);
    unsigned long long index;
    unsigned long long slot_count = 1ULL;
    int byte_sized = 0;
    int element_scale;
    int local_index = find_local(state, name);
    int global_index = find_global(state, name);

    if (local_index < 0 && global_index < 0) {
        backend_set_error(state->backend, "unsupported assignment target in backend");
        return -1;
    }

    if (local_index >= 0) {
        if (state->locals[local_index].stack_bytes <= 1) {
            byte_sized = 1;
        } else if (state->locals[local_index].stack_bytes <= 2) {
            byte_sized = 2;
        } else if (state->locals[local_index].stack_bytes <= 4) {
            byte_sized = 4;
        } else {
            slot_count = (unsigned long long)(state->locals[local_index].stack_bytes / 8);
            if (slot_count == 0ULL) {
                slot_count = 1ULL;
            }
        }
    }

    element_scale = byte_sized != 0 ? byte_sized : 8;
    if (zero_initializer(state, name, (int)backend_type_storage_bytes(state, object_type))) return -1;
    expr_begin(&parser, state, expr);
    if (consume_zero_initializer(&parser) && parser.current.kind == EXPR_TOKEN_EOF) return 0;

    if ((starts_with(skip_spaces(object_type), "struct:") || starts_with(skip_spaces(object_type), "union:")) &&
        !text_contains(skip_spaces(object_type), "*") &&
        emit_named_object_initializer_store(state, name, object_type, expr) == 0) {
        return 0;
    }

    index = 0ULL;
    if (emit_flat_initializer_store(&parser, state, name, element_scale, byte_sized, &index, slot_count) != 0) {
        return -1;
    }

    if (parser.current.kind != EXPR_TOKEN_EOF) {
        backend_set_error(state->backend, "unsupported primary expression in backend");
        return -1;
    }

    return 0;
}

static int emit_object_call_into_name(BackendState *state, const char *name, const char *expr) {
    ExprParser parser;
    char function_name[COMPILER_IR_NAME_CAPACITY];

    expr_begin(&parser, state, expr);
    if (parser.current.kind != EXPR_TOKEN_IDENTIFIER) {
        return -1;
    }
    rt_copy_string(function_name, sizeof(function_name), parser.current.text);
    expr_next(&parser);
    if (parser.current.kind != EXPR_TOKEN_PUNCT ||
        !names_equal(parser.current.text, "(") ||
        !function_returns_object(state, function_name)) {
        return -1;
    }
    if (emit_named_call(&parser, function_name, name) != 0) {
        return -1;
    }
    return parser.current.kind == EXPR_TOKEN_EOF ? 0 : -1;
}

int emit_object_copy_store(BackendState *state, const char *name, const char *expr) {
    ExprParser parser;
    int byte_sized = 0;
    int local_index = find_local(state, name);
    int bytes = 0;
    int direct_store_size = -1;
    const char *question, *colon;

    /* Aggregate conditional arms produce addresses, even for objects that
       fit in the result registers. Copy the selected value, not its address. */
    if (!ir_find_top_level_conditional(expr, &question, &colon)) {
        if (emit_expression(state, expr)) return -1;
        return emit_copy_object_to_name(state, name);
    }

    expr_begin(&parser, state, expr);

    if (emit_object_call_into_name(state, name, expr) == 0) {
        return 0;
    }

    if (local_index >= 0) {
        bytes = state->locals[local_index].stack_bytes;
    }
    if (bytes == 1) {
        direct_store_size = 1;
    } else if (bytes == 2) {
        direct_store_size = 2;
    } else if (bytes == 4) {
        direct_store_size = 4;
    } else if (bytes > 0 && bytes <= backend_stack_slot_size(state)) {
        direct_store_size = 0;
    }

    if (expr_looks_like_compound_literal(&parser) || expr_may_be_object_lvalue_source(&parser)) {
        if (expr_parse_lvalue_address(&parser, &byte_sized) != 0) {
            return -1;
        }
        return emit_copy_object_to_name(state, name);
    }

    if (emit_expression(state, expr) != 0) {
        return -1;
    }

    if (local_index >= 0 && direct_store_size >= 0) {
        return emit_local_address(state, state->locals[local_index].offset, backend_is_aarch64(state) ? "x9" : "%rcx") == 0 &&
               emit_store_to_address_register(state, backend_is_aarch64(state) ? "x9" : "%rcx", direct_store_size) == 0 ? 0 : -1;
    }

    return emit_copy_object_to_name(state, name);
}

int emit_object_copy_to_pointer_name(BackendState *state, const char *dst_pointer_name, const char *expr, int bytes) {
    ExprParser parser;
    int byte_sized = 0;
    const char *question, *colon;
    if (!ir_find_top_level_conditional(expr, &question, &colon)) {
        if (emit_load_name(state, dst_pointer_name) || emit_push_value(state) || emit_expression(state, expr)) return -1;
        return emit_copy_object_to_pushed_address(state, bytes);
    }

    expr_begin(&parser, state, expr);

    if (parser.current.kind == EXPR_TOKEN_IDENTIFIER) {
        char function_name[COMPILER_IR_NAME_CAPACITY];
        ExprParser call_parser = parser;

        rt_copy_string(function_name, sizeof(function_name), parser.current.text);
        expr_next(&call_parser);
        if (call_parser.current.kind == EXPR_TOKEN_PUNCT &&
            names_equal(call_parser.current.text, "(") &&
            function_returns_object(state, function_name)) {
            if (emit_load_name(state, dst_pointer_name) != 0 ||
                emit_push_value(state) != 0 ||
                emit_named_object_call_to_pushed_address(&call_parser, function_name) != 0) {
                return -1;
            }
            return call_parser.current.kind == EXPR_TOKEN_EOF ? 0 : -1;
        }
    }

    expr_begin(&parser, state, expr);
    if (expr_may_be_object_lvalue_source(&parser)) {
        if (emit_load_name(state, dst_pointer_name) != 0 ||
            emit_push_value(state) != 0 ||
            expr_parse_lvalue_address(&parser, &byte_sized) != 0) {
            return -1;
        }
        return emit_copy_object_to_pushed_address(state, bytes);
    }

    return -1;
}
