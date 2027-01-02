/* Integer NEON subset for the freestanding AArch64 headers. */
#include "backend_arm64.h"

static int vector_count(const char *type) {
    if (names_equal(type, "struct:__ncc_u8x16") || names_equal(type, "struct:__ncc_u16x8")) return 1;
    if (names_equal(type, "struct:__ncc_u8x16x2")) return 2;
    if (names_equal(type, "struct:__ncc_u8x16x3")) return 3;
    if (names_equal(type, "struct:__ncc_u8x16x4")) return 4;
    return 0;
}

static int operand_count(ExprParser *p) {
    ExprParser probe = *p;
    char type[128];
    expr_infer_result_type(&probe, type, sizeof(type));
    return vector_count(type);
}

static int transfer(BackendState *s, int store, int reg, int base, int count) {
    if (base < 0) return -1;
    for (int k = 0; k < count; ++k)
        if (arm_vector(s, store ? V_STR : V_LDR, reg+k, base, 16*k)) return -1;
    return 0;
}

/* Use x29 even when an outer expression already has operands on the stack. */
static int frame_offset(ExprParser *p, const char *name, int count) {
    BackendState *s = p->state;
    int i = find_local(s, name);
    if (i < 0) return 0;
    const BackendLocal *local = &s->locals[i];
    int slots = vector_count(local->type_text);
    if (!slots || local->indirect_object || local->static_storage || local->offset > 256 ||
        local->offset < slots * 16) return 0;
    ExprParser probe = *p;
    int offset = -local->offset;
    if (p->current.kind != EXPR_TOKEN_EOF) {
        expr_next(&probe);
        if (expr_match_punct(&probe, ".")) {
            if (slots == 1 || !names_equal(probe.current.text, "val")) return 0;
            expr_next(&probe);
            if (!expr_match_punct(&probe, "[") || probe.current.kind != EXPR_TOKEN_NUMBER ||
                probe.current.number_is_floating || (unsigned long long)probe.current.number_value >= (unsigned)slots) return 0;
            offset += (int)probe.current.number_value * 16;
            slots = 1;
            expr_next(&probe);
            if (!expr_match_punct(&probe, "]")) return 0;
        }
    }
    if (count != slots) return 0;
    *p = probe;
    return offset;
}

static int frame_transfer(BackendState *s, int store, int reg, int count, int offset) {
    for (int k = 0; k < count; ++k)
        if (arm_vector(s, store ? V_STUR : V_LDUR, reg+k, 29, offset+16*k)) return -1;
    return 0;
}

static int cached_reg(ExprParser *p, int pointer) {
    if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return -1;
    int i = find_local(p->state, p->current.text);
    if (i < 0) return -1;
    const BackendLocal *local = &p->state->locals[i];
    if (local->cached_register < 0 || local->pointer_depth != pointer ||
        (pointer && !names_equal(local->type_text, "unsigned char*") &&
         !names_equal(local->type_text, "char*"))) return -1;
    expr_next(p);
    return arm_register(arm_cached_reg(p->state, local->cached_register));
}

static int immediate(ExprParser *p, unsigned min, unsigned max) {
    if (p->current.kind != EXPR_TOKEN_NUMBER || p->current.number_is_floating ||
        p->current.number_value < min || p->current.number_value > max) return -1;
    int n = (int)p->current.number_value;
    expr_next(p);
    return n;
}

/* A scalar argument must not call out while earlier operands occupy
   caller-saved vector registers. */
static int scalar(ExprParser *p) {
    ExprParser probe = *p;
    int base = cached_reg(&probe, 1);
    if (base >= 0 && expr_match_punct(&probe, "+")) {
        int index = cached_reg(&probe, 0);
        int extra = -1, second = -1;
        if (index >= 0 && expr_match_punct(&probe, "+")) {
            second = cached_reg(&probe, 0);
            if (second < 0) extra = immediate(&probe, 0, 4095);
            if (extra < 0 && second < 0) index = -1;
        }
        if (index >= 0 && (names_equal(probe.current.text, ")") || names_equal(probe.current.text, ","))) {
            if (arm_regs(p->state, A64_ADD, 1, 0, base, index, 0) ||
                (second >= 0 && arm_regs(p->state, A64_ADD, 1, 0, 0, second, 0)) ||
                (extra > 0 && arm_immediate(p->state, A64_ADD, 1, 0, 0, extra))) return -1;
            *p = probe;
            return 0;
        }
    }
    int depth = 0;
    for (IrOperand *v = p->operand; v && v != p->stop && v->next; v = v->next) {
        if (v->token.kind == EXPR_TOKEN_PUNCT) {
            if (!depth && (names_equal(v->token.text, ",") || names_equal(v->token.text, ")"))) break;
            if (names_equal(v->token.text, "(")) ++depth;
            if (names_equal(v->token.text, ")")) --depth;
        }
        if (v->token.kind == EXPR_TOKEN_IDENTIFIER && names_equal(v->next->token.text, "(") &&
            !names_equal(v->token.text, "sizeof")) return -1;
    }
    return expr_parse_assignment(p);
}

/* Each subtree produces contiguous registers at d. Only the live left
   operands are reserved during descent into the right subtree. */
static int vector_value(ExprParser *p, int d, int count) {
    BackendState *s = p->state;
    int width;
    if (!count || d + count > 32) return -1;
    if (!starts_with(p->current.text, "__builtin_neon_")) {
        if (p->current.kind == EXPR_TOKEN_IDENTIFIER) {
            int offset = frame_offset(p, p->current.text, count);
            if (offset) return frame_transfer(s, 0, d, count, offset);
        }
        if (operand_count(p) != count || expr_parse_lvalue_address(p, &width)) return -1;
        return transfer(s, 0, d, 0, count);
    }
    const char *op = p->current.text + 15;
    expr_next(p);
    if (!expr_match_punct(p, "(")) return -1;
    if (starts_with(op, "ld")) {
        int n = names_equal(op, "ld1") ? 1 : names_equal(op, "ld1x2") ? 2 :
                names_equal(op, "ld3") ? 3 : names_equal(op, "ld4") || names_equal(op, "ld1x4") ? 4 : 0;
        if (count != n || scalar(p) || !expr_match_punct(p, ")")) return -1;
        if (names_equal(op, "ld3") || names_equal(op, "ld4"))
            return arm_vector(s, n == 3 ? V_LD3 : V_LD4, d, 0, 0);
        return transfer(s, 0, d, 0, n);
    }
    if (count != 1) return -1;
    if (names_equal(op, "dup8") || names_equal(op, "dup16")) {
        ExprParser probe = *p;
        int src = cached_reg(&probe, 0);
        if (src >= 0 && expr_match_punct(&probe, ")")) {
            *p = probe;
            return arm_vector(s, names_equal(op, "dup8") ? V_DUP_B : V_DUP_H, d, src, 0);
        }
        if (scalar(p) || !expr_match_punct(p, ")")) return -1;
        return arm_vector(s, names_equal(op, "dup8") ? V_DUP_B : V_DUP_H, d, 0, 0);
    }
    int table = names_equal(op, "tbl2") ? 2 : names_equal(op, "tbl4") ? 4 : 0;
    if (vector_value(p, d, table ? table : 1)) return -1;
    if (names_equal(op, "not") || names_equal(op, "eqz")) {
        if (!expr_match_punct(p, ")")) return -1;
        if (names_equal(op, "not")) return arm_vector(s, V_NOT, d, d, 0);
        if (d == 31 || arm_vector(s, V_MOVI, d+1, 0, 0)) return -1;
        return arm_vector(s, V_CMEQ_B, d, d, d+1);
    }
    if (!expr_match_punct(p, ",")) return -1;
    if (names_equal(op, "shr")) {
        int shift = immediate(p, 1, 8);
        if (shift < 0 || !expr_match_punct(p, ")")) return -1;
        return arm_vector(s, V_USHR_B, d, d, shift);
    }
    int rhs = d + (table ? table : 1);
    int extend = names_equal(op, "tbx4");
    if (vector_value(p, rhs, extend ? 4 : 1)) return -1;
    if (extend || names_equal(op, "pair")) {
        int third = rhs + (extend ? 4 : 1);
        if (!expr_match_punct(p, ",") || vector_value(p, third, 1) || !expr_match_punct(p, ")")) return -1;
        if (extend) return arm_vector(s, V_TBX4, d, rhs, third);
        if (arm_vector(s, V_CMEQ_B, rhs, d, rhs) || arm_vector(s, V_CMEQ_B, d, d, third)) return -1;
        return arm_vector(s, V_ORR, d, d, rhs);
    }
    if (names_equal(op, "sli") || names_equal(op, "ext")) {
        int ext = names_equal(op, "ext");
        if (!expr_match_punct(p, ",")) return -1;
        int imm = immediate(p, 0, ext ? 15 : 7);
        if (imm < 0 || !expr_match_punct(p, ")")) return -1;
        if (ext) return arm_vector(s, V_EXT, d, d, rhs | (imm << 5));
        return arm_vector(s, V_SLI, d, rhs, imm);
    }
    if (!expr_match_punct(p, ")")) return -1;
    if (table) return arm_vector(s, table == 2 ? V_TBL2 : V_TBL4, d, d, rhs);
    if (names_equal(op, "le")) return arm_vector(s, V_CMHS, d, rhs, d);
    if (names_equal(op, "padal")) return arm_vector(s, V_PADAL, d, rhs, 0);
    static const struct { char name[6]; ArmVectorOp code; } ops[] = {
        {"eq", V_CMEQ_B}, {"or", V_ORR}, {"xor", V_EOR}, {"and", V_AND}, {"bic", V_BIC},
        {"test", V_TEST}, {"add", V_ADD_B}, {"sub", V_SUB_B}, {"shl", V_SHL}
    };
    for (size_t i = 0; i < sizeof(ops)/sizeof(ops[0]); ++i)
        if (names_equal(op, ops[i].name)) return arm_vector(s, ops[i].code, d, d, rhs);
    return -1;
}

int arm_first_hit(BackendState *s, unsigned reg) {
    /* A zero mask gives CLZ=64, i.e. the one-past-end lane. */
    return arm_vector(s, V_SHRN, reg, reg, 0) || arm_float(s, A64_FROM_DOUBLE, 0, reg, 0) ||
           arm_vector(s, V_RBIT, 0, 0, 0) || arm_vector(s, V_CLZ, 0, 0, 0) ||
           arm_immediate(s, A64_LSR, 1, 0, 0, 2) ? -1 : 0;
}

static int scalar_result(const char *op) {
    return names_equal(op, "max") || names_equal(op, "sum") ||
           names_equal(op, "lane") || names_equal(op, "first");
}

int arm_neon_scalar(ExprParser *p) {
    BackendState *s = p->state;
    const char *op = p->current.text + 15;
    expr_next(p);
    if (scalar_result(op) && expr_match_punct(p, "(") && !vector_value(p, 16, 1)) {
        if (names_equal(op, "lane") && expr_match_punct(p, ",")) {
            int lane = immediate(p, 0, 15);
            if (lane >= 0 && expr_match_punct(p, ")")) return arm_vector(s, V_LANE, 0, 16, lane);
        } else if (!names_equal(op, "lane") && expr_match_punct(p, ")")) {
            if (names_equal(op, "first")) return arm_first_hit(s, 16);
            if (arm_vector(s, names_equal(op, "max") ? V_MAX : V_SUM_H, 16, 16, 0)) return -1;
            return arm_vector(s, V_FMOV, 0, 16, 0);
        }
    }
    backend_set_error_with_line(s->backend, "invalid AArch64 scalar intrinsic", op);
    return -1;
}

int arm_neon_statement(BackendState *s, const IrInstruction *op) {
    ExprParser p;
    IrRange range = {op->operands, 0};
    expr_begin_range(&p, s, range);
    int count, width;
    if (op->op == IR_STORE) {
        count = vector_count(lookup_name_type_text(s, op->name));
        if (!count) return 0;
        if (vector_value(&p, 16, count) || p.current.kind != EXPR_TOKEN_EOF) return -1;
        int offset = frame_offset(&p, op->name, count);
        if (offset) return frame_transfer(s, 1, 16, count, offset) ? -1 : 1;
        if (emit_address_of_name(s, op->name) || transfer(s, 1, 16, 0, count)) return -1;
    } else if (starts_with(p.current.text, "__builtin_neon_st")) {
        const char *store = p.current.text + 15;
        count = names_equal(store, "st1") ? 1 : names_equal(store, "st1x2") ? 2 : names_equal(store, "st3") ? 3 :
                names_equal(store, "st4") || names_equal(store, "st1x4") ? 4 : 0;
        expr_next(&p);
        if (!count || !expr_match_punct(&p, "(") || scalar(&p) || !expr_match_punct(&p, ",") ||
            emit_push_value(s) || vector_value(&p, 16, count) || !expr_match_punct(&p, ")") ||
            p.current.kind != EXPR_TOKEN_EOF) return -1;
        int base = arm_take_operand(s, 9);
        if (base < 0) return -1;
        if (starts_with(store, "st1")) {
            if (transfer(s, 1, 16, base, count)) return -1;
        } else if (arm_vector(s, count == 3 ? V_ST3 : V_ST4, 16, base, 0)) return -1;
    } else {
        IrOperand *v = op->operands;
        while (v && !names_equal(v->token.text, "=")) v = v->next;
        if (!v || !v->next || !starts_with(v->next->token.text, "__builtin_neon_") ||
            scalar_result(v->next->token.text + 15)) return 0;
        count = operand_count(&p);
        if (!count) return -1;
        int offset = p.current.kind == EXPR_TOKEN_IDENTIFIER ? frame_offset(&p, p.current.text, count) : 0;
        if (!offset && (expr_parse_lvalue_address(&p, &width) || emit_push_value(s))) return -1;
        if (p.operand != v || !expr_match_punct(&p, "=") ||
            vector_value(&p, 16, count) || p.current.kind != EXPR_TOKEN_EOF) return -1;
        if (offset) return frame_transfer(s, 1, 16, count, offset) ? -1 : 1;
        if (transfer(s, 1, 16, arm_take_operand(s, 9), count)) return -1;
    }
    return 1;
}
