/* Branch condition lowering helpers. */

#include "backend_arm64.h"

static int punct(const IrOperand *item, const char *op) {
    return item && item->token.kind == EXPR_TOKEN_PUNCT && names_equal(item->token.text, op);
}

static void unwrap(IrRange *range) {
    while (range->first != range->stop && punct(range->first, "(") && range->first->match &&
           range->first->match->next == range->stop) {
        range->stop = range->first->match;
        range->first = range->first->next;
    }
}

static const ExprToken *single_operand(IrRange range) {
    unwrap(&range);
    if (range.first == range.stop || range.first->next != range.stop) return 0;
    return &range.first->token;
}

static int zero_literal(IrRange range) {
    const ExprToken *token = single_operand(range);
    return token && token->kind == EXPR_TOKEN_NUMBER && !token->number_is_floating && !token->number_value;
}

static int branch_name_is_direct_loadable(const BackendState *state, const char *name) {
    return find_local(state, name) >= 0 ||
           find_global(state, name) >= 0 ||
           find_constant(state, name) >= 0 ||
           is_function_name(state, name) ||
           names_equal(name, "NULL") ||
           names_equal(name, "errno") ||
           name_looks_like_macro_constant(name);
}

static int simple_operand(BackendState *state, const ExprToken *token) {
    if (!token) return 0;
    if (token->kind == EXPR_TOKEN_IDENTIFIER) return branch_name_is_direct_loadable(state, token->text);
    return token->kind == EXPR_TOKEN_CHAR || (token->kind == EXPR_TOKEN_NUMBER && !token->number_is_floating);
}

static int emit_x86_cmp_immediate_rax(BackendState *state, long long value) {
    unsigned long long magnitude;
    char digits[32];
    char line[96];

    if (value < -2147483648LL || value > 2147483647LL) {
        if (emit_load_immediate_register(state, "%rcx", value) != 0) {
            return -1;
        }
        return emit_instruction(state, "cmpq %rcx, %rax");
    }

    if (value < 0) {
        magnitude = (unsigned long long)(-(value + 1LL)) + 1ULL;
        rt_copy_string(line, sizeof(line), "cmpq $-");
    } else {
        magnitude = (unsigned long long)value;
        rt_copy_string(line, sizeof(line), "cmpq $");
    }
    rt_unsigned_to_string(magnitude, digits, sizeof(digits));
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), digits);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rax");
    return emit_instruction(state, line);
}

static int emit_x86_branch_false_simple_compare(BackendState *state, IrRange lhs, IrRange rhs,
                                                const char *mnemonic, const char *label) {
    const ExprToken *a = single_operand(lhs);
    const ExprToken *b = single_operand(rhs);
    if (!simple_operand(state, a) || !simple_operand(state, b)) return 0;
    int left_name = a->kind == EXPR_TOKEN_IDENTIFIER;
    int right_name = b->kind == EXPR_TOKEN_IDENTIFIER;
    if (right_name && emit_load_name_into_register(state, b->text, "%rcx")) return -1;
    if (left_name ? emit_load_name_into_register(state, a->text, "%rax") :
                    emit_load_immediate_register(state, "%rax", a->number_value)) return -1;
    if (right_name ? emit_instruction(state, "cmpq %rcx, %rax") :
                     emit_x86_cmp_immediate_rax(state, b->number_value)) return -1;
    int seeded = left_name ? backend_seed_block_cache_from_register(state, find_local(state, a->text), "%rax") : 0;
    if (seeded < 0 || (!seeded && right_name &&
        backend_seed_block_cache_from_register(state, find_local(state, b->text), "%rcx") < 0)) return -1;
    return emit_jump_to_label(state, mnemonic, label) == 0 ? 1 : -1;
}

static const char *branch_false_jump_for_compare(BackendState *state, const char *op, int use_unsigned) {
    if (backend_is_aarch64(state)) {
        if (names_equal(op, "==")) return "b.ne";
        if (names_equal(op, "!=")) return "b.eq";
        if (use_unsigned && names_equal(op, "<")) return "b.hs";
        if (use_unsigned && names_equal(op, "<=")) return "b.hi";
        if (use_unsigned && names_equal(op, ">")) return "b.ls";
        if (use_unsigned && names_equal(op, ">=")) return "b.lo";
        if (names_equal(op, "<")) return "b.ge";
        if (names_equal(op, "<=")) return "b.gt";
        if (names_equal(op, ">")) return "b.le";
        if (names_equal(op, ">=")) return "b.lt";
    } else {
        if (names_equal(op, "==")) return "jne";
        if (names_equal(op, "!=")) return "je";
        if (use_unsigned && names_equal(op, "<")) return "jae";
        if (use_unsigned && names_equal(op, "<=")) return "ja";
        if (use_unsigned && names_equal(op, ">")) return "jbe";
        if (use_unsigned && names_equal(op, ">=")) return "jb";
        if (names_equal(op, "<")) return "jge";
        if (names_equal(op, "<=")) return "jg";
        if (names_equal(op, ">")) return "jle";
        if (names_equal(op, ">=")) return "jl";
    }
    return 0;
}

static void branch_type(BackendState *state, IrRange range, char *type) {
    ExprParser parser;
    expr_begin_range(&parser, state, range);
    expr_value_type(&parser, type, 1);
}

static int emit_branch_false_fallback(BackendState *state, IrRange range, const char *label) {
    char type[128];
    branch_type(state, range, type);
    if (emit_expression_range(state, range) || compare_scalar_zero(state, type)) return -1;
    return emit_jump_to_label(state, backend_is_aarch64(state) ? "b.eq" : "je", label);
}

static int emit_branch_false_compare(BackendState *state, IrRange range, IrOperand *cmp, const char *label) {
    IrRange lhs = {range.first, cmp};
    IrRange rhs = {cmp->next, range.stop};
    char a[128], b[128];
    branch_type(state, lhs, a);
    branch_type(state, rhs, b);
    if (!*a || !*b || text_contains(a, "double") || text_contains(b, "double") ||
        text_contains(a, "__int128") || text_contains(b, "__int128") ||
        type_is_unsigned_like(a) != type_is_unsigned_like(b))
        return emit_branch_false_fallback(state, range, label);
    const char *mnemonic = branch_false_jump_for_compare(state, cmp->token.text, type_is_unsigned_like(a));
    if (!mnemonic) return emit_branch_false_fallback(state, range, label);
    if (cmp->precedence == 6 && (zero_literal(lhs) || zero_literal(rhs))) {
        if (zero_literal(rhs)) {
            if (emit_expression_range(state, lhs)) return -1;
        } else if (emit_expression_range(state, rhs)) return -1;
        if (emit_cmp_zero(state)) return -1;
        return emit_jump_to_label(state, mnemonic, label);
    }
    if (!backend_is_aarch64(state)) {
        int result = emit_x86_branch_false_simple_compare(state, lhs, rhs, mnemonic, label);
        if (result) return result < 0 ? -1 : 0;
    }
    if (emit_expression_range(state, lhs) || emit_push_value(state) || emit_expression_range(state, rhs)) return -1;
    if (backend_is_aarch64(state)) {
        if (arm_regs(state, A64_MOV, 1, 2, 0, 0, 0) || emit_pop_to_register(state, "x1") ||
            arm_regs(state, A64_CMP, 1, 1, 2, 0, 0)) return -1;
    } else if (emit_instruction(state, "movq %rax, %rcx") || emit_pop_to_register(state, "%rax") ||
               emit_instruction(state, "cmpq %rcx, %rax")) return -1;
    return emit_jump_to_label(state, mnemonic, label);
}

/* Split only when && or a single comparison is the outermost operation.
   Matched groups skip nested calls, indexes and parenthesized subexpressions. */
static int emit_branch_false_range(BackendState *state, IrRange range, const char *label) {
    unwrap(&range);
    if (range.first == range.stop) {
        backend_set_error(state->backend, "empty branch condition in backend");
        return -1;
    }
    IrOperand *cmp = 0, *and_at = 0;
    int comparisons = 0, bitwise = 0;
    for (IrOperand *v = range.first; v != range.stop; v = v->next) {
        if (v->token.kind != EXPR_TOKEN_PUNCT) continue;
        if (v->match && v->match->end > v->end) {
            v = v->match;
            continue;
        }
        if (v->precedence == 1 || punct(v, "?") || punct(v, ",") ||
            (!v->precedence && text_contains(v->token.text, "=")))
            return emit_branch_false_fallback(state, range, label);
        if (v->precedence == 2 && !and_at) and_at = v;
        if (v->precedence >= 3 && v->precedence <= 5) bitwise = 1;
        if (v->precedence == 6 || v->precedence == 7) {
            ++comparisons;
            cmp = v;
        }
    }
    if (and_at) {
        for (IrOperand *v = and_at; v != range.stop; v = v->next) {
            if (v->match && v->match->end > v->end) {
                v = v->match;
            } else if (v->precedence == 2) {
                IrRange term = {range.first, v};
                if (emit_branch_false_range(state, term, label)) return -1;
                range.first = v->next;
            }
        }
        return emit_branch_false_range(state, range, label);
    }
    if (backend_is_aarch64(state)) {
        int result = arm_try_scalar(state, range, 0, label, ARM_VALUE);
        if (result) return result < 0 ? -1 : 0;
    }
    if (comparisons == 1 && !bitwise) return emit_branch_false_compare(state, range, cmp, label);
    return emit_branch_false_fallback(state, range, label);
}

int emit_branch_false(BackendState *state, IrOperand *first, const char *label) {
    IrRange range = {first, first};
    while (range.stop->next) range.stop = range.stop->next;
    return emit_branch_false_range(state, range, label);
}
