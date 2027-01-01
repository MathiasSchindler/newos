/* Register lowering for bounded, side-effect-free integer expressions. */
#include "backend_internal.h"
#include "ir_internal.h"

const char *arm_cached_reg(const BackendState *state, int index) {
    static const char leaf[ARM_LEAF_REGS][4] = {"x12", "x13", "x14", "x15", "x17", "x16", "x8"};
    static const char saved[ARM_SAVED_REGS][4] = {"x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28"};
    return state->arm_scalar_leaf ? leaf[index] : saved[index];
}

static void append(char *line, const char *part) {
    size_t n = rt_strlen(line);
    rt_copy_string(line + n, 96 - n, part);
}

static void append_reg(char *line, const char *reg, int wide) {
    append(line, wide ? "x" : "w");
    append(line, reg + 1);
}

int arm_copy_scalar(BackendState *state, const char *dst, const char *src, int width) {
    if (!width && names_equal(dst, src)) return 0;
    char line[96];
    rt_copy_string(line, sizeof(line), width == -4 ? "sxtw " : "mov ");
    append_reg(line, dst, width != 4);
    append(line, ", ");
    append_reg(line, src, !width);
    return emit_instruction(state, line);
}

int arm_arg_size(const BackendState *state, const char *type) {
    if (!backend_is_darwin(state) || text_contains(type, "*") || text_contains(type, "[") ||
        decl_requires_object_storage(type)) return 8;
    int width = type_access_size(type, 1);
    if (width < 0) width = -width;
    return width == 1 || width == 2 || width == 4 ? width : 8;
}

int arm_stack_slot(int *bytes, int size) {
    int offset = (*bytes + size - 1) & -size;
    *bytes = offset + size;
    return offset;
}

static int stack_access(BackendState *state, const char *op, int offset) {
    char line[96];
    rt_copy_string(line, sizeof(line), op);
    if (offset > 32760) {
        if (emit_aarch64_offset_address(state, "x10", "sp", offset, "x11")) return -1;
        append(line, ", [x10]");
        return emit_instruction(state, line);
    }
    append(line, ", [sp, #");
    rt_unsigned_to_string((unsigned int)offset, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
    append(line, "]");
    return emit_instruction(state, line);
}

/* Flat integer aggregates use one or two GPRs. Do not classify nested
   or floating-point aggregates as integer pairs. */
int arm_small_object(const BackendState *s, const char *type) {
    if (!backend_is_aarch64(s) || !starts_with(type, "struct:") ||
        text_contains(type, "*") || text_contains(type, "[")) return 0;
    int size = lookup_aggregate_size(s, type);
    if (size != 4 && size != 8 && size != 12 && size != 16) return 0;
    int found = 0;
    for (size_t i = 0; i < s->aggregate_member_count; ++i) {
        const BackendAggregateMember *field = &s->aggregate_members[i];
        if (!names_equal(field->aggregate_name, type + 7)) continue;
        if (text_contains(field->type_text, "double") || text_contains(field->type_text, "__int128") ||
            decl_requires_object_storage(field->type_text)) return 0;
        found = 1;
    }
    return found ? size : 0;
}

int arm_load_object(BackendState *state, int bytes) {
    if (bytes == 12 && emit_instruction(state, "ldr w1, [x0, #8]")) return -1;
    return emit_instruction(state, bytes == 16 ? "ldp x0, x1, [x0]" :
                             bytes >= 8 ? "ldr x0, [x0]" : "ldr w0, [x0]");
}

int arm_save_result(BackendState *state, const char *type, int count) {
    int bytes = arm_small_object(state, type);
    if (!bytes) return 0;
    if (stack_access(state, "ldr x9", (count - 1) * 16)) return -1;
    if (bytes == 12 && emit_instruction(state, "str w1, [x9, #8]")) return -1;
    return emit_instruction(state, bytes == 16 ? "stp x0, x1, [x9]" :
                             bytes >= 8 ? "str x0, [x9]" : "str w0, [x9]");
}

/* Expression evaluation stages values in reverse order in 16-byte slots.
   Spill overflow arguments below that area so no unread argument is lost. */
int arm_move_arguments(BackendState *s, int *count, unsigned long long doubles, const int *sizes, int hidden) {
    int gp = 0, fp = 0, bytes = 0;
    int regs[32], offsets[32];
    for (int i = 0; i < *count; ++i) {
        int is_fp = (doubles >> i) & 1U;
        /* A pair which does not fit entirely in GPRs starts on the stack. */
        if (i >= hidden && sizes[i] > 8 && gp == 7) ++gp;
        regs[i] = i < hidden ? 8 : is_fp ? fp++ : gp++;
        if (i >= hidden && regs[i] >= 8) {
            regs[i] = -1;
            offsets[i] = arm_stack_slot(&bytes, sizes[i] > 8 || sizes[i] < 0 ? 8 : sizes[i]);
        }
    }
    /* Negative widths denote indirect aggregate arguments. The caller
       owns the copy even when the callee is compiled by another compiler. */
    int copy = (bytes + 15) & ~15;
    bytes = copy;
    for (int i = hidden; i < *count; ++i) {
        if (sizes[i] < 0) {
            if (sizes[i] < -BACKEND_MAX_OBJECT_STACK_BYTES || bytes > BACKEND_MAX_OBJECT_STACK_BYTES + sizes[i]) {
                backend_set_error(s->backend, "aggregate argument area exceeds stack capacity");
                return -1;
            }
            bytes += (15 - sizes[i]) & ~15;
        }
    }
    bytes = (bytes + 15) & ~15;
    if (bytes > 4095) {
        if (emit_load_immediate_register(s, "x9", bytes) || emit_instruction(s, "sub sp, sp, x9")) return -1;
    } else if (bytes) {
        char line[64] = "sub sp, sp, #";
        rt_unsigned_to_string((unsigned int)bytes, line + 13, sizeof(line) - 13);
        if (emit_instruction(s, line)) return -1;
    }
    for (int i = hidden; i < *count; ++i) {
        if (sizes[i] >= 0) continue;
        int source = bytes + (*count - 1 - i) * 16;
        if (emit_aarch64_offset_address(s, "x0", "sp", copy, "x9") || emit_push_value(s) ||
            stack_access(s, "ldr x0", source + 16) ||
            emit_copy_object_to_pushed_address(s, -sizes[i]) ||
            stack_access(s, "str x0", source)) return -1;
        copy += (15 - sizes[i]) & ~15;
    }
    for (int i = 0; i < *count; ++i) {
        int is_fp = (doubles >> i) & 1U;
        char load[] = "ldr x9";
        if (regs[i] >= 0 && !is_fp) load[5] = (char)('0' + regs[i]);
        if (stack_access(s, load, bytes + (*count - 1 - i) * 16)) return -1;
        if (regs[i] < 0) {
            const char *store = sizes[i] == 1 ? "strb w9" : sizes[i] == 2 ? "strh w9" :
                                sizes[i] == 4 ? "str w9" : "str x9";
            if (stack_access(s, store, offsets[i])) return -1;
        } else if (is_fp) {
            char move[] = "fmov d0, x9";
            move[6] = (char)('0' + regs[i]);
            if (emit_instruction(s, move)) return -1;
        }
    }
    *count += bytes / 16;
    return 0;
}

typedef struct ArmValue {
    const char *reg;
    const char *base;
    const BackendLocal *frame;
    IrIntegerType type;
    unsigned int literal;
    int load;
    int cast_width;
    char op[3];
    struct ArmValue *lhs;
    struct ArmValue *rhs;
} ArmValue;

typedef struct {
    ExprParser parser;
    ArmValue nodes[48];
    int count;
    int temps;
} ArmPlan;

static ArmValue *node(ArmPlan *plan) {
    if (plan->count == 48) return 0;
    ArmValue *v = &plan->nodes[plan->count++];
    rt_memset(v, 0, sizeof(*v));
    return v;
}

static const BackendLocal *cached(BackendState *state, const char *name) {
    int i = find_local(state, name);
    return i >= 0 && state->locals[i].cached_register >= 0 ? &state->locals[i] : 0;
}

static IrIntegerType integer_type(const char *type) {
    int uns = starts_with(type, "unsigned ");
    if (text_contains(type, "long")) return uns ? IR_ULONG : IR_LONG;
    return uns ? IR_UINT : IR_INT;
}

static int precedence(const char *op) {
    if (names_equal(op, "|")) return 1;
    if (names_equal(op, "^")) return 2;
    if (names_equal(op, "&")) return 3;
    if (names_equal(op, "==") || names_equal(op, "!=")) return 4;
    if (names_equal(op, "<") || names_equal(op, ">") || names_equal(op, "<=") || names_equal(op, ">=")) return 5;
    if (names_equal(op, "<<") || names_equal(op, ">>")) return 6;
    if (names_equal(op, "+") || names_equal(op, "-")) return 7;
    if (names_equal(op, "*") || names_equal(op, "/") || names_equal(op, "%")) return 8;
    return 0;
}

static ArmValue *binary(ArmPlan *plan, ArmValue *lhs, const char *op, ArmValue *rhs) {
    if (!lhs || !rhs) return 0;
    ArmValue *v = node(plan);
    if (!v) return 0;
    v->lhs = lhs;
    v->rhs = rhs;
    rt_copy_string(v->op, sizeof(v->op), op);
    int p = precedence(op);
    v->type = p == 4 || p == 5 ? IR_INT : lhs->type > rhs->type ? lhs->type : rhs->type;
    if (p == 6) v->type = lhs->type;
    return v;
}

static int element_access(const BackendLocal *local, IrIntegerType *type) {
    char element[128];
    if (local->pointer_depth != 1 || text_contains(local->type_text, "[")) return 0;
    copy_indexed_result_type(local->type_text, element, sizeof(element));
    *type = IR_INT;
    if (names_equal(element, "unsigned char")) return 1;
    if (names_equal(element, "char") || names_equal(element, "signed char")) return -1;
    if (names_equal(element, "unsigned short")) return 2;
    if (names_equal(element, "short")) return -2;
    *type = integer_type(element);
    if (names_equal(element, "int")) return -4;
    if (names_equal(element, "unsigned int")) return 4;
    if (names_equal(element, "long") || names_equal(element, "unsigned long")) return 8;
    return 0;
}

static int scalar_local(const BackendLocal *local) {
    const char *t = local->type_text;
    return !local->static_storage && !local->is_array && !local->pointer_depth &&
           (names_equal(t, "int") || names_equal(t, "unsigned int") ||
            names_equal(t, "long") || names_equal(t, "unsigned long"));
}

static ArmValue *parse(ArmPlan *plan, int min, int depth);

/* Match only pointer expressions with a known scalar element type. */
static ArmValue *dereference(ArmPlan *plan, int depth) {
    ExprParser *p = &plan->parser;
    int group = expr_match_punct(p, "(");
    const BackendLocal *local = p->current.kind == EXPR_TOKEN_IDENTIFIER ? cached(p->state, p->current.text) : 0;
    ArmValue *index = 0;
    if (group && (!local || !local->pointer_depth)) {
        index = parse(plan, 8, depth + 1);
        if (!index || !expr_match_punct(p, "+") || p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
        local = cached(p->state, p->current.text);
    }
    ArmValue *v = node(plan);
    if (!local || !v) return 0;
    v->load = element_access(local, &v->type);
    if (!v->load) return 0;
    v->base = arm_cached_reg(p->state, local->cached_register);
    expr_next(p);
    if (index) {
        v->rhs = index;
    } else if (group && expr_match_punct(p, "+")) {
        /* A second additive operator could be pointer arithmetic rather
           than part of the index; only consume a multiplicative operand. */
        v->rhs = parse(plan, 8, depth + 1);
    } else {
        v->rhs = node(plan);
        if (v->rhs) v->rhs->op[0] = '#';
    }
    if (!v->rhs || (group && !expr_match_punct(p, ")"))) return 0;
    return v;
}

static ArmValue *parse(ArmPlan *plan, int min, int depth) {
    ExprParser *p = &plan->parser;
    if (depth > 12) return 0;
    ArmValue *v;
    if (p->current.kind == EXPR_TOKEN_PUNCT &&
        (names_equal(p->current.text, "-") || names_equal(p->current.text, "!") ||
         names_equal(p->current.text, "~") || names_equal(p->current.text, "+"))) {
        char op = p->current.text[0];
        expr_next(p);
        ArmValue *operand = parse(plan, 9, depth + 1);
        if (!operand) return 0;
        v = operand;
        if (op != '+') {
            v = node(plan);
            if (!v) return 0;
            v->op[0] = op == '-' ? 'N' : op;
            v->lhs = operand;
            v->type = op == '!' ? IR_INT : operand->type;
        }
    } else if (expr_match_punct(p, "*")) {
        v = dereference(plan, depth);
        if (!v) return 0;
    } else if (p->current.kind == EXPR_TOKEN_PUNCT && names_equal(p->current.text, "(") &&
               expr_looks_like_cast(p)) {
        char type[128];
        expr_copy_cast_type_text(p, type, sizeof(type));
        if (!expr_match_punct(p, ")") || text_contains(type, "*") || text_contains(type, "[") ||
            text_contains(type, ":") || text_contains(type, "__int128") || names_equal(type, "_Bool")) return 0;
        const char *base = starts_with(type, "unsigned ") ? type + 9 :
                           starts_with(type, "signed ") ? type + 7 : type;
        if (!names_equal(base, "char") && !names_equal(base, "short") && !names_equal(base, "int") &&
            !names_equal(base, "long") && !names_equal(base, "size_t")) return 0;
        int width = type_access_size(type, 1);
        v = node(plan);
        if (!v) return 0;
        v->lhs = parse(plan, 9, depth + 1);
        if (!v->lhs) return 0;
        v->op[0] = 'C';
        v->cast_width = width;
        v->type = !width ? (type_is_unsigned_like(type) ? IR_ULONG : IR_LONG) : width == 4 ? IR_UINT : IR_INT;
    } else if (expr_match_punct(p, "(")) {
        v = parse(plan, 1, depth + 1);
        if (!v || !expr_match_punct(p, ")")) return 0;
    } else {
        v = node(plan);
        if (!v) return 0;
        if (p->current.kind == EXPR_TOKEN_NUMBER && !p->current.number_is_floating &&
            (unsigned long long)p->current.number_value <= 0xffffffffULL) {
            v->literal = (unsigned int)p->current.number_value;
            v->op[0] = '#';
            int wide = text_contains(p->current.text, "l") || text_contains(p->current.text, "L") ||
                       (!p->current.number_is_unsigned && v->literal > 0x7fffffffU);
            v->type = p->current.number_is_unsigned ? (wide ? IR_ULONG : IR_UINT) : (wide ? IR_LONG : IR_INT);
            expr_next(p);
        } else if (p->current.kind == EXPR_TOKEN_IDENTIFIER) {
            int index = find_local(p->state, p->current.text);
            if (index < 0) return 0;
            const BackendLocal *local = &p->state->locals[index];
            if (local->cached_register >= 0) v->reg = arm_cached_reg(p->state, local->cached_register);
            else if (scalar_local(local) && !compiler_ir_mentions_volatile(p->state->ir, local->name))
                v->frame = local;
            else return 0;
            v->type = integer_type(local->type_text);
            expr_next(p);
            if (local->pointer_depth) {
                v->load = element_access(local, &v->type);
                if (!v->load || !expr_match_punct(p, "[")) return 0;
                v->base = v->reg;
                v->reg = 0;
                v->rhs = parse(plan, 1, depth + 1);
                if (!v->rhs || !expr_match_punct(p, "]")) return 0;
            }
        } else return 0;
    }
    while (p->current.kind == EXPR_TOKEN_PUNCT) {
        int prec = precedence(p->current.text);
        if (prec < min) break;
        char op[3];
        rt_copy_string(op, sizeof(op), p->current.text);
        expr_next(p);
        ArmValue *rhs = parse(plan, prec + 1, depth + 1);
        v = binary(plan, v, op, rhs);
        if (!v) return 0;
    }
    return v;
}

static int immediate_rhs(const ArmValue *v) {
    if (v->rhs->op[0] != '#') return 0;
    int prec = precedence(v->op);
    if (prec == 6) return v->rhs->literal < (v->type >= IR_LONG ? 64U : 32U);
    if (v->op[0] == '/' || v->op[0] == '%') return v->rhs->literal != 0 && v->rhs->literal < 65536;
    return v->rhs->literal < 4096 && (prec == 4 || prec == 5 || prec == 7);
}

static int fuse_product(const ArmValue *v) {
    return v->op[0] == '+' && v->lhs->op[0] == '*' && v->type == v->lhs->type && !immediate_rhs(v);
}

static int immediate_index(const ArmValue *v) {
    return v->op[0] == '#' && v->literal < 4096;
}

/* Allocate the operands before emission. A subtree's scratch registers
   become available again as soon as its parent consumes the result. */
static int assign_regs(ArmPlan *plan, ArmValue *v, const char *dest) {
    static const char scratch[][3] = {"x0","x1","x2","x3","x4","x5","x6","x7"};
    if (v->reg) return 1;
    int first = plan->temps;
    if (fuse_product(v)) {
        if (!assign_regs(plan, v->lhs->lhs, 0) || !assign_regs(plan, v->lhs->rhs, 0)) return 0;
        v->lhs->reg = "x11";
    } else if (v->lhs && !assign_regs(plan, v->lhs, 0)) return 0;
    if (v->rhs && !(v->load ? immediate_index(v->rhs) : immediate_rhs(v)) &&
        !assign_regs(plan, v->rhs, 0)) return 0;
    plan->temps = first;
    if (dest) v->reg = dest;
    else {
        if (plan->temps >= 8) return 0;
        v->reg = scratch[plan->temps++];
    }
    return 1;
}

static const char *condition(const char *op, int uns, int invert) {
    if (names_equal(op, "==")) return invert ? "ne" : "eq";
    if (names_equal(op, "!=")) return invert ? "eq" : "ne";
    int less = op[0] == '<';
    int inclusive = op[1] == '=';
    if (invert) { less = !less; inclusive = !inclusive; }
    if (less) return uns ? (inclusive ? "ls" : "lo") : (inclusive ? "le" : "lt");
    return uns ? (inclusive ? "hs" : "hi") : (inclusive ? "ge" : "gt");
}

static int comparison(const ArmValue *v) {
    return precedence(v->op) == 4 || precedence(v->op) == 5;
}

/* A shifted register is free in ADD. For 2^k +/- 1 use a separate
   temporary for the addend so the multiplicand survives an in-place update. */
static int shifted_product(BackendState *s, const ArmValue *v, const ArmValue *x,
                           unsigned int factor, int wide) {
    if (factor < 2 || factor >= 65536) return 0;
    unsigned int power = 2, shift = 1;
    while (power + 1 < factor) { power <<= 1; ++shift; }
    if (factor + 1 < power) return 0;
    const char *base = v->rhs->reg;
    char line[96];
    if (power != factor) {
        rt_copy_string(line, sizeof(line), factor < power ? "sub " : "add ");
        append_reg(line, v->lhs->reg, wide);
        append(line, ", ");
        append_reg(line, base, wide);
        append(line, ", ");
        append_reg(line, x->reg, wide);
        if (emit_instruction(s, line)) return -1;
        base = v->lhs->reg;
    }
    rt_copy_string(line, sizeof(line), "add ");
    append_reg(line, v->reg, wide);
    append(line, ", ");
    append_reg(line, base, wide);
    append(line, ", ");
    append_reg(line, x->reg, wide);
    append(line, ", lsl #");
    rt_unsigned_to_string(shift, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
    return emit_instruction(s, line) ? -1 : 1;
}

static int reg_op(BackendState *s, const char *op, int wide, const char *out,
                  const char *a, const char *b, const char *c) {
    char line[96];
    rt_copy_string(line, sizeof(line), op);
    append_reg(line, out, wide);
    append(line, ", ");
    append_reg(line, a, wide);
    append(line, ", ");
    append_reg(line, b, wide);
    if (c) {
        append(line, ", ");
        append_reg(line, c, wide);
    }
    return emit_instruction(s, line);
}

static int shift_by(BackendState *s, const char *op, int wide, const char *out, const char *src, unsigned shift) {
    char line[96];
    rt_copy_string(line, sizeof(line), op);
    append_reg(line, out, wide);
    append(line, ", ");
    append_reg(line, src, wide);
    append(line, ", #");
    rt_unsigned_to_string(shift, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
    return emit_instruction(s, line);
}

/* For d in [2^k,2^(k+1)), a rounded-up reciprocal with width+k bits
   suffices when its error is at most 2^k. Otherwise use one more bit
   and fold the implicit high bit into an overflow-free average. */
static unsigned long long reciprocal(unsigned d, unsigned k, int wide, int *extra) {
    unsigned long long magic;
    unsigned residue;
    if (wide) {
        /* Non-powers of two never divide 2^64 exactly. Extend the
           quotient k bits without depending on host 128-bit arithmetic. */
        magic = ~0ULL / d;
        residue = (unsigned)(~0ULL % d) + 1;
        for (unsigned bit = 0; bit < k; ++bit) {
            residue *= 2;
            magic = magic * 2 + (residue >= d);
            if (residue >= d) residue -= d;
        }
    } else {
        unsigned long long scale = 1ULL << (32 + k);
        magic = scale / d;
        residue = (unsigned)(scale % d);
    }
    *extra = d - residue > (1U << k);
    if (*extra) magic = magic * 2 + (2U * residue >= d);
    return wide ? magic + 1 : (unsigned)(magic + 1);
}

static int quotient(BackendState *s, const char *src, unsigned d, unsigned k, int wide) {
    int extra;
    unsigned long long magic = reciprocal(d, k, wide, &extra);
    if (emit_load_immediate_register(s, "x9", (long long)magic)) return -1;
    if (wide) {
        if (reg_op(s, "umulh ", 1, "x9", src, "x9", 0)) return -1;
    } else {
        char line[96] = "umull x9, ";
        append_reg(line, src, 0);
        append(line, ", w9");
        if (emit_instruction(s, line)) return -1;
        if (!extra) return shift_by(s, "lsr ", 1, "x9", "x9", 32 + k);
        if (emit_instruction(s, "lsr x9, x9, #32")) return -1;
    }
    if (extra && (reg_op(s, "sub ", wide, "x10", src, "x9", 0) ||
                  shift_by(s, "lsr ", wide, "x10", "x10", 1) ||
                  reg_op(s, "add ", wide, "x9", "x9", "x10", 0))) return -1;
    return shift_by(s, "lsr ", wide, "x9", "x9", k);
}

static int divide(BackendState *s, const ArmValue *v) {
    int wide = v->type >= IR_LONG;
    int uns = v->type == IR_UINT || v->type == IR_ULONG;
    const char *x = v->lhs->reg;
    const char *divisor = v->rhs->reg;
    const char *out = v->reg;
    int remainder = v->op[0] == '%';
    if (!divisor) {
        unsigned d = v->rhs->literal, k = 0;
        if (d == 1) {
            if (remainder) return emit_load_immediate_register(s, out, 0);
            return arm_copy_scalar(s, out, x, wide ? 0 : uns ? 4 : -4);
        }
        while ((d >> k) > 1U) ++k;
        if (!(d & (d - 1))) {
            if (uns && remainder) {
                char line[96] = "and ";
                append_reg(line, out, wide);
                append(line, ", ");
                append_reg(line, x, wide);
                append(line, ", #");
                rt_unsigned_to_string(d - 1, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
                return emit_instruction(s, line);
            }
            if (uns) return shift_by(s, "lsr ", wide, out, x, k);
            /* Bias negative dividends so ASR rounds toward zero. */
            unsigned bits = wide ? 64 : 32;
            if (shift_by(s, "asr ", wide, "x9", x, bits - 1) ||
                shift_by(s, "lsr ", wide, "x9", "x9", bits - k) ||
                reg_op(s, "add ", wide, "x9", x, "x9", 0) ||
                shift_by(s, "asr ", wide, "x9", "x9", k)) return -1;
        } else {
            if (!uns && (shift_by(s, "asr ", wide, "x11", x, wide ? 63 : 31) ||
                         reg_op(s, "eor ", wide, "x10", x, "x11", 0) ||
                         reg_op(s, "sub ", wide, "x10", "x10", "x11", 0))) return -1;
            if (quotient(s, uns ? x : "x10", d, k, wide)) return -1;
            if (!uns && (reg_op(s, "eor ", wide, "x9", "x9", "x11", 0) ||
                         reg_op(s, "sub ", wide, "x9", "x9", "x11", 0))) return -1;
        }
        if (remainder && emit_load_immediate_register(s, "x10", d)) return -1;
        divisor = "x10";
    } else if (reg_op(s, uns ? "udiv " : "sdiv ", wide, "x9", x, divisor, 0)) return -1;
    if (remainder) {
        if (reg_op(s, "msub ", wide, out, "x9", divisor, x)) return -1;
    } else if (arm_copy_scalar(s, out, "x9", wide ? 0 : 4)) return -1;
    return v->type == IR_INT ? arm_copy_scalar(s, out, out, -4) : 0;
}

static int indexed(BackendState *s, int access, int store, const char *value,
                   const char *base, const ArmValue *index) {
    int bytes = access < 0 ? -access : access;
    char line[96];
    const char *op = store ? (bytes == 1 ? "strb " : bytes == 2 ? "strh " : "str ") :
        access == -1 ? "ldrsb " : access == -2 ? "ldrsh " : access == -4 ? "ldrsw " :
        bytes == 1 ? "ldrb " : bytes == 2 ? "ldrh " : "ldr ";
    rt_copy_string(line, sizeof(line), op);
    append_reg(line, value, bytes == 8 || (!store && access < 0));
    append(line, ", [");
    append(line, base);
    if (index->reg) {
        append(line, ", ");
        append(line, index->reg);
        if (bytes > 1) append(line, bytes == 2 ? ", lsl #1" : bytes == 4 ? ", lsl #2" : ", lsl #3");
    } else if (index->literal) {
        append(line, ", #");
        size_t pos = rt_strlen(line);
        rt_unsigned_to_string(index->literal * (unsigned)bytes, line + pos, sizeof(line) - pos);
    }
    append(line, "]");
    return emit_instruction(s, line);
}

static int branch_zero(BackendState *s, const char *reg, int wide, int nonzero, const char *label) {
    char op[96];
    rt_copy_string(op, sizeof(op), nonzero ? "cbnz " : "cbz ");
    append_reg(op, reg, wide);
    append(op, ",");
    return emit_jump_to_label(s, op, label);
}

static int lower(BackendState *s, const ArmValue *v, const char *branch, ArmUse use) {
    char line[96];
    if (!v->rhs) {
        if (v->op[0] == '#') return emit_load_immediate_register(s, v->reg, v->literal);
        if (v->lhs) {
            if (lower(s, v->lhs, 0, ARM_VALUE)) return -1;
            const char *src = v->lhs->reg;
            if (v->op[0] == 'C') {
                int width = v->cast_width;
                if (!width || width == 4 || width == -4) return arm_copy_scalar(s, v->reg, src, width);
                rt_copy_string(line, sizeof(line), width == 1 ? "uxtb " : width == -1 ? "sxtb " :
                               width == 2 ? "uxth " : "sxth ");
                append_reg(line, v->reg, width < 0);
                append(line, ", ");
                append_reg(line, src, 0);
                return emit_instruction(s, line);
            }
            if (v->op[0] == '!') {
                rt_copy_string(line, sizeof(line), "cmp ");
                append_reg(line, src, v->lhs->type >= IR_LONG);
                append(line, ", #0");
                if (emit_instruction(s, line)) return -1;
                rt_copy_string(line, sizeof(line), "cset ");
                append_reg(line, v->reg, 0);
                append(line, ", eq");
                return emit_instruction(s, line);
            }
            rt_copy_string(line, sizeof(line), v->op[0] == '~' ? "mvn " : "neg ");
            append_reg(line, v->reg, v->type >= IR_LONG);
            append(line, ", ");
            append_reg(line, src, v->type >= IR_LONG);
            if (emit_instruction(s, line)) return -1;
            return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
        }
        if (v->frame) {
            if (emit_local_address(s, v->frame->offset, "x9")) return -1;
            return emit_load_from_address_into_register(s, "x9", v->reg, type_access_size(v->frame->type_text, 1));
        }
        return 0;
    }
    if (v->load) {
        if (v->rhs->reg && lower(s, v->rhs, 0, ARM_VALUE)) return -1;
        return indexed(s, v->load, 0, v->reg, v->base, v->rhs);
    }
    if (v->op[0] == '+' && !v->lhs->rhs && comparison(v->rhs)) {
        const ArmValue *test = v->rhs;
        if (lower(s, v->lhs, 0, ARM_VALUE) || lower(s, test, 0, ARM_INCREMENT)) return -1;
        IrIntegerType type = test->lhs->type > test->rhs->type ? test->lhs->type : test->rhs->type;
        rt_copy_string(line, sizeof(line), "cinc ");
        append_reg(line, v->reg, v->type >= IR_LONG);
        append(line, ", ");
        append_reg(line, v->lhs->reg, v->type >= IR_LONG);
        append(line, ", ");
        append(line, condition(test->op, type == IR_UINT || type == IR_ULONG, 0));
        if (emit_instruction(s, line)) return -1;
        return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
    }
    if (fuse_product(v)) {
        const ArmValue *mul = v->lhs;
        const ArmValue *x = mul->lhs->op[0] == '#' ? mul->rhs : mul->lhs;
        const ArmValue *factor = x == mul->lhs ? mul->rhs : mul->lhs;
        if (lower(s, x, 0, ARM_VALUE)) return -1;
        if (factor->op[0] != '#' && lower(s, factor, 0, ARM_VALUE)) return -1;
        if (lower(s, v->rhs, 0, ARM_VALUE)) return -1;
        int wide = v->type >= IR_LONG;
        if (factor->op[0] == '#') {
            int shifted = shifted_product(s, v, x, factor->literal, wide);
            if (shifted < 0) return -1;
            if (shifted) return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
        }
        if (factor->op[0] == '#' && lower(s, factor, 0, ARM_VALUE)) return -1;
        rt_copy_string(line, sizeof(line), "madd ");
        append_reg(line, v->reg, wide);
        append(line, ", ");
        append_reg(line, mul->lhs->reg, wide);
        append(line, ", ");
        append_reg(line, mul->rhs->reg, wide);
        append(line, ", ");
        append_reg(line, v->rhs->reg, wide);
        if (emit_instruction(s, line)) return -1;
        return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
    }
    if (lower(s, v->lhs, 0, ARM_VALUE) || (v->rhs->reg && lower(s, v->rhs, 0, ARM_VALUE))) return -1;
    if (v->op[0] == '/' || v->op[0] == '%') return divide(s, v);
    if (precedence(v->op) == 6) {
        const char *shift = v->op[0] == '<' ? "lsl " : v->type == IR_UINT || v->type == IR_ULONG ? "lsr " : "asr ";
        if (v->rhs->reg) {
            if (reg_op(s, shift, v->type >= IR_LONG, v->reg, v->lhs->reg, v->rhs->reg, 0)) return -1;
        } else if (shift_by(s, shift, v->type >= IR_LONG, v->reg, v->lhs->reg, v->rhs->literal)) return -1;
        return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
    }
    IrIntegerType common = v->lhs->type > v->rhs->type ? v->lhs->type : v->rhs->type;
    int wide = common >= IR_LONG;
    int cmp = comparison(v);
    char op = v->op[0];
    if (branch && cmp && (op == '=' || op == '!') && !v->rhs->reg && !v->rhs->literal) {
        return branch_zero(s, v->lhs->reg, wide, (op == '!') == (use == ARM_BACKEDGE), branch);
    }
    rt_copy_string(line, sizeof(line), cmp ? "cmp " : op == '+' ? "add " : op == '-' ? "sub " :
                   op == '*' ? "mul " : op == '&' ? "and " : op == '^' ? "eor " : "orr ");
    if (!cmp) {
        append_reg(line, v->reg, wide);
        append(line, ", ");
    }
    append_reg(line, v->lhs->reg, wide);
    append(line, ", ");
    if (v->rhs->reg) append_reg(line, v->rhs->reg, wide);
    else {
        append(line, "#");
        rt_unsigned_to_string(v->rhs->literal, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
    }
    if (emit_instruction(s, line)) return -1;
    if (cmp) {
        if (use == ARM_INCREMENT) return 0;
        const char *cond = condition(v->op, common == IR_UINT || common == IR_ULONG, branch && use != ARM_BACKEDGE);
        if (branch) {
            rt_copy_string(line, sizeof(line), "b.");
            append(line, cond);
            return emit_jump_to_label(s, line, branch);
        }
        rt_copy_string(line, sizeof(line), "cset ");
        append_reg(line, v->reg, 0);
        append(line, ", ");
        append(line, cond);
        return emit_instruction(s, line);
    }
    return common == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
}

static int store_indexed(ArmPlan *plan, ArmValue *address) {
    ExprParser *p = &plan->parser;
    BackendState *s = p->state;
    if (!address || !address->load || !expr_match_punct(p, "=")) return 0;
    ArmValue *index = address->rhs;
    ArmValue *value = parse(plan, 1, 0);
    if (!value || p->current.kind != EXPR_TOKEN_EOF ||
        (!immediate_index(index) && !assign_regs(plan, index, 0)) || !assign_regs(plan, value, 0)) return 0;
    if (index->reg && lower(s, index, 0, ARM_VALUE)) return -1;
    if (lower(s, value, 0, ARM_VALUE)) return -1;
    if (indexed(s, address->load, 1, value->reg, address->base, index)) return -1;
    return 1;
}

static const BackendLocal *destination(BackendState *s, const char *name) {
    int i = find_local(s, name);
    if (i < 0) return 0;
    const BackendLocal *local = &s->locals[i];
    if (local->cached_register >= 0) return local;
    return scalar_local(local) && !compiler_ir_mentions_volatile(s->ir, name) ? local : 0;
}

static void start_expr(ExprParser *p, BackendState *s, const char *text) {
    p->state = s;
    p->cursor = text;
    expr_next(p);
}

static const BackendLocal *take_local(ExprParser *p) {
    if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
    const BackendLocal *local = cached(p->state, p->current.text);
    expr_next(p);
    return local;
}

/* Issue independent loads before the dependent updates. Only cached
   accumulators are written, so no store can alias a later read. */
int arm_schedule_loads(BackendState *s, size_t first) {
    const CompilerIr *ir = s->ir;
    if (first + 1 >= ir->count || !starts_with(ir->lines[first+1], "eval ") ||
        !text_contains(ir->lines[first], "+=")) return 0;
    ArmPlan plan;
    plan.count = plan.temps = 0;
    const BackendLocal *dst[4];
    ArmValue *load[4];
    int n = 0;
    for (; n < 4 && first + n < ir->count; ++n) {
        const char *line = ir->lines[first + n];
        if (!starts_with(line, "eval ") || compiler_ir_mentions_volatile(ir, line)) break;
        int independent = 1;
        for (int k = 0; k < n; ++k)
            if (line_references_identifier(line, dst[k]->name)) independent = 0;
        if (!independent) break;
        ExprParser *p = &plan.parser;
        start_expr(p, s, line + 5);
        dst[n] = take_local(p);
        if (!dst[n] || !names_equal(dst[n]->type_text, "unsigned int") || !expr_match_punct(p, "+=")) break;
        load[n] = parse(&plan, 1, 0);
        if (!load[n] || !load[n]->load || p->current.kind != EXPR_TOKEN_EOF ||
            !assign_regs(&plan, load[n], 0)) break;
    }
    if (n < 2) return 0;
    for (int k = 0; k < n; ++k)
        if (lower(s, load[k], 0, ARM_VALUE)) return -1;
    for (int k = 0; k < n; ++k) {
        const char *reg = arm_cached_reg(s, dst[k]->cached_register);
        if (reg_op(s, "add ", 0, reg, reg, load[k]->reg, 0)) return -1;
    }
    return n;
}

typedef struct {
    const BackendLocal *index;
    const BackendLocal *bound;
    const BackendLocal *dst;
    const char *base;
    int bytes;
    int store;
    char op;
    unsigned constant;
    unsigned magic;
    unsigned shift;
} VectorLoop;

static const BackendLocal *incremented(ExprParser *p) {
    int prefix = expr_match_punct(p, "++");
    const BackendLocal *local = take_local(p);
    if (!prefix && !expr_match_punct(p, "++")) return 0;
    return p->current.kind == EXPR_TOKEN_EOF ? local : 0;
}

/* Recognize a single unit-stride operation. The original scalar loop is
   retained for short inputs, residual elements and unsafe overlap. */
static int vector_plan(BackendState *s, size_t first, size_t latch, const char *test, VectorLoop *loop) {
    const CompilerIr *ir = s->ir;
    if (latch < first + 2 || !starts_with(ir->lines[latch-1], "eval ")) return 0;
    ArmPlan plan;
    plan.count = 0;
    ExprParser *p = &plan.parser;
    start_expr(p, s, test);
    loop->index = take_local(p);
    if (!loop->index || !expr_match_punct(p, "<")) return 0;
    loop->bound = take_local(p);
    if (!loop->bound || p->current.kind != EXPR_TOKEN_EOF || loop->index == loop->bound ||
        !names_equal(loop->index->type_text, loop->bound->type_text) ||
        (!names_equal(loop->index->type_text, "unsigned int") &&
         !names_equal(loop->index->type_text, "unsigned long"))) return 0;
    start_expr(p, s, ir->lines[latch-1] + 5);
    if (incremented(p) != loop->index) return 0;
    size_t end = latch - 1;
    if (end > first + 1 && names_equal(ir->lines[first], "scope-enter") &&
        names_equal(ir->lines[end-1], "scope-exit")) {
        ++first;
        --end;
    }
    const char *body = ir->lines[first];
    if (compiler_ir_mentions_volatile(ir, body)) return 0;
    int conditional = starts_with(body, "brfalse ");
    if (conditional) {
        if (end != first + 3 || !starts_with(ir->lines[first+1], "eval ") ||
            !starts_with(ir->lines[first+2], "label ")) return 0;
        start_expr(p, s, ir->lines[first+1] + 5);
        loop->dst = incremented(p);
        start_expr(p, s, body + 8);
    } else {
        if (end != first + 1 || !starts_with(body, "eval ")) return 0;
        start_expr(p, s, body + 5);
        loop->dst = take_local(p);
        if (expr_match_punct(p, "[")) {
            if (take_local(p) != loop->index || !expr_match_punct(p, "]") || !expr_match_punct(p, "=")) return 0;
            loop->store = 1;
        } else if (!expr_match_punct(p, "+=")) return 0;
    }
    if (!loop->dst || loop->dst == loop->index || loop->dst == loop->bound ||
        !names_equal(loop->dst->type_text, loop->store ? "unsigned int*" : "unsigned int")) return 0;
    ArmValue *value = parse(&plan, 1, 0);
    if (!value) return 0;
    if (conditional) {
        if (!expr_match_punct(p, "->") || !names_equal(p->current.text, ir->lines[first+2] + 6)) return 0;
    } else if (p->current.kind != EXPR_TOKEN_EOF) return 0;
    if (!conditional && !loop->store && value->op[0] == '^') {
        ArmValue *prev = value->rhs;
        value = value->lhs;
        const char *i = arm_cached_reg(s, loop->index->cached_register);
        if (prev->load != 4 || value->load != 4 || !names_equal(value->base, prev->base) ||
            prev->rhs->op[0] != '-' || !prev->rhs->lhs->reg || !names_equal(prev->rhs->lhs->reg, i) ||
            prev->rhs->rhs->op[0] != '#' || prev->rhs->rhs->literal != 1) return 0;
        loop->op = '^';
    } else if (!value->load) {
        if (!value->rhs || value->rhs->op[0] != '#') return 0;
        if (loop->store) {
            if (!names_equal(value->op, "+") && !names_equal(value->op, "-") && !names_equal(value->op, "^")) return 0;
        } else if (!conditional && names_equal(value->op, "%")) {
            unsigned d = value->rhs->literal;
            if (value->type != IR_UINT || value->lhs->load != 4 || !d || d >= 65536 || !(d & (d - 1))) return 0;
            while ((d >> loop->shift) > 1) ++loop->shift;
            int extra;
            loop->magic = (unsigned)reciprocal(d, loop->shift, 0, &extra);
            if (extra) return 0;
        } else if (!names_equal(value->op, "==") && !names_equal(value->op, ">")) return 0;
        loop->op = value->op[0];
        loop->constant = value->rhs->literal;
        value = value->lhs;
    } else if (conditional) return 0;
    if (value->load != 4 && (value->load != 1 || loop->store || loop->constant > 255)) return 0;
    if (!value->rhs->reg || !names_equal(value->rhs->reg, arm_cached_reg(s, loop->index->cached_register))) return 0;
    loop->base = value->base;
    loop->bytes = value->load;
    return 1;
}

static int vector_remainder(BackendState *s, unsigned shift) {
    char line[96] = "ushr v6.4s, v6.4s, #";
    size_t n = rt_strlen(line);
    rt_unsigned_to_string(shift, line + n, sizeof(line) - n);
    for (int i = 0; i < 2; ++i) {
        if (emit_instruction(s, i ? "umull v6.2d, v1.2s, v2.2s" : "umull v6.2d, v0.2s, v2.2s") ||
            emit_instruction(s, i ? "umull2 v7.2d, v1.4s, v2.4s" : "umull2 v7.2d, v0.4s, v2.4s") ||
            emit_instruction(s, "uzp2 v6.4s, v6.4s, v7.4s") || emit_instruction(s, line) ||
            emit_instruction(s, i ? "mls v1.4s, v6.4s, v3.4s" : "mls v0.4s, v6.4s, v3.4s")) return -1;
    }
    return 0;
}

static int add_shifted(BackendState *s, int wide, const char *dst, const char *base,
                       const char *index, unsigned shift) {
    char line[96] = "add ";
    append_reg(line, dst, wide);
    append(line, ", ");
    append_reg(line, base, wide);
    append(line, ", ");
    append_reg(line, index, wide);
    if (shift) {
        append(line, ", lsl #");
        rt_unsigned_to_string(shift, line + rt_strlen(line), sizeof(line) - rt_strlen(line));
    }
    return emit_instruction(s, line);
}

int arm_vector_loop(BackendState *s, size_t first, size_t latch, const char *condition_text, const char *test) {
    VectorLoop loop = {0};
    if (!vector_plan(s, first, latch, condition_text, &loop)) return 0;
    const char *index = arm_cached_reg(s, loop.index->cached_register);
    const char *bound = arm_cached_reg(s, loop.bound->cached_register);
    const char *dst = arm_cached_reg(s, loop.dst->cached_register);
    int wide = names_equal(loop.index->type_text, "unsigned long");
    int bytes = loop.bytes == 1;
    unsigned shift = bytes ? 5 : 3;
    char label[64] = "vector_";
    rt_unsigned_to_string(first, label + 7, sizeof(label) - 7);
    char line[96] = "cmp ";
    append_reg(line, index, wide);
    append(line, ", ");
    append_reg(line, bound, wide);
    if (emit_instruction(s, line) || emit_jump_to_label(s, "b.hs", test) ||
        reg_op(s, "sub ", wide, "x2", bound, index, 0) ||
        shift_by(s, "lsr ", wide, "x2", "x2", shift) ||
        branch_zero(s, "x2", wide, 0, test) ||
        add_shifted(s, 1, "x0", loop.base, index, bytes ? 0 : 2)) return -1;
    if (loop.store) {
        /* A forward store less than one batch ahead can change a later
           input within that batch. Falling back also covers in-place use. */
        if (reg_op(s, "sub ", 1, "x3", dst, loop.base, 0) ||
            emit_instruction(s, "cmp x3, #32") || emit_jump_to_label(s, "b.lo", test) ||
            add_shifted(s, 1, "x1", dst, index, 2)) return -1;
    } else if (emit_instruction(s, "movi v4.4s, #0") || emit_instruction(s, "movi v5.4s, #0")) return -1;
    int adjacent = !loop.store && loop.op == '^';
    if (adjacent) {
        if (branch_zero(s, index, wide, 0, test) || emit_instruction(s, "sub x1, x0, #4")) return -1;
    } else if (loop.op == '%') {
        if (emit_load_immediate_register(s, "x3", loop.magic) || emit_instruction(s, "dup v2.4s, w3") ||
            emit_load_immediate_register(s, "x3", loop.constant) || emit_instruction(s, "dup v3.4s, w3")) return -1;
    } else if (loop.op && (emit_load_immediate_register(s, "x3", loop.constant) ||
                           emit_instruction(s, bytes ? "dup v2.16b, w3" : "dup v2.4s, w3"))) return -1;
    if (add_shifted(s, wide, index, index, "x2", shift)) return -1;
    char scoped[128];
    write_label_name(s, scoped, sizeof(scoped), label);
    rt_copy_string(scoped + rt_strlen(scoped), sizeof(scoped) - rt_strlen(scoped), ":");
    if (emit_line(s, scoped) || emit_instruction(s, "ldr q0, [x0]") ||
        emit_instruction(s, "ldr q1, [x0, #16]") || emit_instruction(s, "add x0, x0, #32")) return -1;
    if (adjacent) {
        if (emit_instruction(s, "ldr q2, [x1]") || emit_instruction(s, "ldr q3, [x1, #16]") ||
            emit_instruction(s, "add x1, x1, #32") ||
            emit_instruction(s, "eor v0.16b, v0.16b, v2.16b") ||
            emit_instruction(s, "eor v1.16b, v1.16b, v3.16b")) return -1;
    } else if (loop.op == '%') {
        if (vector_remainder(s, loop.shift)) return -1;
    } else if (loop.op) {
        const char *op = loop.op == '=' ? "cmeq " : loop.op == '>' ? "cmhi " :
                         loop.op == '+' ? "add " : loop.op == '-' ? "sub " : "eor ";
        int byte_op = bytes || loop.op == '^';
        for (int i = 0; i < 2; ++i) {
            rt_copy_string(line, sizeof(line), op);
            if (byte_op) append(line, i ? "v1.16b, v1.16b, v2.16b" : "v0.16b, v0.16b, v2.16b");
            else append(line, i ? "v1.4s, v1.4s, v2.4s" : "v0.4s, v0.4s, v2.4s");
            if (emit_instruction(s, line)) return -1;
        }
    }
    if (loop.store) {
        if (emit_instruction(s, "str q0, [x1]") || emit_instruction(s, "str q1, [x1, #16]") ||
            emit_instruction(s, "add x1, x1, #32")) return -1;
    } else if (bytes) {
        if (loop.op && (emit_instruction(s, "ushr v0.16b, v0.16b, #7") ||
                        emit_instruction(s, "ushr v1.16b, v1.16b, #7"))) return -1;
        if (emit_instruction(s, "uaddlp v0.8h, v0.16b") || emit_instruction(s, "uaddlp v1.8h, v1.16b") ||
            emit_instruction(s, "uadalp v4.4s, v0.8h") || emit_instruction(s, "uadalp v5.4s, v1.8h")) return -1;
    } else {
        int mask = loop.op == '=' || loop.op == '>';
        if (emit_instruction(s, mask ? "sub v4.4s, v4.4s, v0.4s" : "add v4.4s, v4.4s, v0.4s") ||
            emit_instruction(s, mask ? "sub v5.4s, v5.4s, v1.4s" : "add v5.4s, v5.4s, v1.4s")) return -1;
    }
    if (emit_instruction(s, "sub x2, x2, #1") || branch_zero(s, "x2", 1, 1, label)) return -1;
    if (!loop.store && (emit_instruction(s, "add v4.4s, v4.4s, v5.4s") ||
        emit_instruction(s, "addv s4, v4.4s") || emit_instruction(s, "fmov w3, s4") ||
        reg_op(s, "add ", 0, dst, dst, "x3", 0))) return -1;
    return 1;
}

int arm_try_scalar(BackendState *s, const char *expr, const char *target, const char *branch, ArmUse use) {
    int discard = use == ARM_DISCARD;
    ArmPlan plan;
    plan.count = 0;
    plan.temps = target || discard ? 0 : 1;
    ExprParser *p = &plan.parser;
    p->state = s;
    p->cursor = expr;
    expr_next(p);
    const BackendLocal *dst = target ? destination(s, target) : 0;
    char op[3] = {0};
    int increment = 0;
    if (discard) {
        if (expr_match_punct(p, "*")) return store_indexed(&plan, dereference(&plan, 0));
        if (expr_is_incdec_text(p->current.text)) {
            increment = 1;
            op[0] = p->current.text[0];
            expr_next(p);
        }
        if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
        dst = destination(s, p->current.text);
        if (dst && dst->pointer_depth && !increment) return store_indexed(&plan, parse(&plan, 9, 0));
        expr_next(p);
        if (!increment) {
            if (expr_is_incdec_text(p->current.text)) increment = 1;
            else if (!expr_is_assignment_operator_text(p->current.text)) return 0;
            if (increment) op[0] = p->current.text[0];
            else if (!names_equal(p->current.text, "="))
                rt_copy_string(op, sizeof(op), expr_binary_op_for_assignment(p->current.text));
            expr_next(p);
        }
    }
    if ((discard || target) && (!dst || dst->pointer_depth)) return 0;
    ArmValue *root = increment ? node(&plan) : parse(&plan, 1, 0);
    if (!root || p->current.kind != EXPR_TOKEN_EOF) return 0;
    if (increment) {
        root->literal = 1;
        root->op[0] = '#';
    }
    int frame = dst && dst->cached_register < 0;
    const char *out = dst && !frame ? arm_cached_reg(s, dst->cached_register) : "x0";
    if (use == ARM_INCREMENT) {
        if (frame || !comparison(root)) return 0;
        op[0] = '+';
    }
    if (op[0]) {
        ArmValue *lhs = node(&plan);
        if (!lhs) return 0;
        if (frame) lhs->frame = dst;
        else lhs->reg = out;
        lhs->type = integer_type(dst->type_text);
        root = binary(&plan, lhs, op, root);
        if (!root) return 0;
    }
    if (!assign_regs(&plan, root, out)) return 0;
    if (use == ARM_TEST_ONLY) return 1;
    if (lower(s, root, comparison(root) ? branch : 0, use)) return -1;
    if (branch && !comparison(root)) {
        if (branch_zero(s, root->reg, root->type >= IR_LONG, use == ARM_BACKEDGE, branch)) return -1;
        return 1;
    }
    if (!branch) {
        int conversion = dst && (root->op[0] != '#' || root->literal > 0x7fffffffU) && root->type != integer_type(dst->type_text)
                         ? type_access_size(dst->type_text, 1) : 0;
        if (arm_copy_scalar(s, out, root->reg, conversion)) return -1;
        if (frame && emit_store_name(s, dst->name)) return -1;
        if (!dst) {
            const char *type = function_return_type(s, s->current_function);
            if ((names_equal(type, "int") || names_equal(type, "unsigned int")) && integer_type(type) == root->type)
                return 2;
        }
    }
    return 1;
}
