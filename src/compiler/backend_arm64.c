/* Register lowering for bounded, side-effect-free integer expressions. */
#include "backend_internal.h"
#include "ir_internal.h"

const char *arm_cached_reg(const BackendState *state, int index) {
    static const char leaf[][4] = {"x12", "x13", "x14", "x15", "x17"};
    static const char saved[][4] = {"x19", "x20", "x21", "x22", "x23"};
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
    IrIntegerType type;
    unsigned int literal;
    int load;
    char op[3];
    struct ArmValue *lhs;
    struct ArmValue *rhs;
} ArmValue;

typedef struct {
    ExprParser parser;
    ArmValue nodes[16];
    int count;
    int temps;
} ArmPlan;

static ArmValue *node(ArmPlan *plan) {
    if (plan->count == 16) return 0;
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
    if (names_equal(op, "+") || names_equal(op, "-")) return 6;
    if (names_equal(op, "*")) return 7;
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
    return v;
}

static ArmValue *parse(ArmPlan *plan, int min, int depth) {
    ExprParser *p = &plan->parser;
    if (depth > 12) return 0;
    ArmValue *v;
    if (expr_match_punct(p, "(")) {
        v = parse(plan, 1, depth + 1);
        if (!v || !expr_match_punct(p, ")")) return 0;
    } else {
        v = node(plan);
        if (!v) return 0;
        if (p->current.kind == EXPR_TOKEN_NUMBER && !p->current.number_is_floating &&
            (unsigned long long)p->current.number_value < 65536) {
            v->literal = (unsigned int)p->current.number_value;
            v->op[0] = '#';
            int wide = text_contains(p->current.text, "l") || text_contains(p->current.text, "L");
            v->type = p->current.number_is_unsigned ? (wide ? IR_ULONG : IR_UINT) : (wide ? IR_LONG : IR_INT);
            expr_next(p);
        } else if (p->current.kind == EXPR_TOKEN_IDENTIFIER) {
            const BackendLocal *local = cached(p->state, p->current.text);
            if (!local) return 0;
            v->reg = arm_cached_reg(p->state, local->cached_register);
            v->type = integer_type(local->type_text);
            expr_next(p);
            if (local->pointer_depth) {
                if (local->pointer_depth != 1 || !expr_match_punct(p, "[")) return 0;
                char element[128];
                copy_indexed_result_type(local->type_text, element, sizeof(element));
                if (names_equal(element, "unsigned char")) v->load = 1;
                else if (names_equal(element, "unsigned short")) v->load = 2;
                else if (names_equal(element, "int")) v->load = -4;
                else if (names_equal(element, "unsigned int")) v->load = 4;
                else if (names_equal(element, "long") || names_equal(element, "unsigned long")) v->load = 8;
                else return 0;
                v->type = v->load == 1 || v->load == 2 ? IR_INT : integer_type(element);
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
    return !v->rhs->reg && !v->rhs->lhs && v->rhs->literal < 4096 &&
           (precedence(v->op) == 4 || precedence(v->op) == 5 || precedence(v->op) == 6);
}

/* x0-x7 are free between statements. Never start emitting a partial
   expression if it needs more temporaries than the register budget. */
static int assign_regs(ArmPlan *plan, ArmValue *v, const char *dest) {
    static const char scratch[][3] = {"x0","x1","x2","x3","x4","x5","x6","x7"};
    if (v->reg && !v->load) return 1;
    if (v->lhs && !assign_regs(plan, v->lhs, 0)) return 0;
    if (v->rhs && (v->load || !immediate_rhs(v)) && !assign_regs(plan, v->rhs, 0)) return 0;
    if (v->load) {
        /* Keep the pointer in a leaf and put the load result in its own register. */
        v->lhs = node(plan);
        if (!v->lhs) return 0;
        v->lhs->reg = v->reg;
    }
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
    if (factor < 2) return 0;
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

static int lower(BackendState *s, const ArmValue *v, const char *branch, ArmUse use) {
    char line[96];
    if (!v->rhs) {
        if (v->op[0] == '#') return emit_load_immediate_register(s, v->reg, v->literal);
        return 0;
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
    if (v->op[0] == '+' && v->lhs->op[0] == '*' && v->rhs->reg && v->type == v->lhs->type) {
        const ArmValue *mul = v->lhs;
        const ArmValue *x = mul->lhs->op[0] == '#' ? mul->rhs : mul->lhs;
        const ArmValue *factor = x == mul->lhs ? mul->rhs : mul->lhs;
        if (lower(s, x, 0, ARM_VALUE) || lower(s, v->rhs, 0, ARM_VALUE)) return -1;
        int wide = v->type >= IR_LONG;
        if (factor->op[0] == '#') {
            int shifted = shifted_product(s, v, x, factor->literal, wide);
            if (shifted < 0) return -1;
            if (shifted) return v->type == IR_INT ? arm_copy_scalar(s, v->reg, v->reg, -4) : 0;
        }
        if (lower(s, factor, 0, ARM_VALUE)) return -1;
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
    if (v->load) {
        int scale = v->load == 1 ? 0 : v->load == 2 ? 1 : v->load == 8 ? 3 : 2;
        rt_copy_string(line, sizeof(line), v->load == 1 ? "ldrb " : v->load == 2 ? "ldrh " :
                       v->load == -4 ? "ldrsw " : "ldr ");
        append_reg(line, v->reg, v->load == 8 || v->load == -4);
        append(line, ", [");
        append(line, v->lhs->reg);
        append(line, ", ");
        append(line, v->rhs->reg);
        if (scale) append(line, scale == 1 ? ", lsl #1" : scale == 2 ? ", lsl #2" : ", lsl #3");
        append(line, "]");
        return emit_instruction(s, line);
    }
    IrIntegerType common = v->lhs->type > v->rhs->type ? v->lhs->type : v->rhs->type;
    int wide = common >= IR_LONG;
    int cmp = comparison(v);
    char op = v->op[0];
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

int arm_try_scalar(BackendState *s, const char *expr, const char *target, const char *branch, ArmUse use) {
    if (!s->cached_local_count && !s->cached_param_count &&
        (target || branch || use != ARM_VALUE || *expr < '0' || *expr > '9')) return 0;
    int discard = use == ARM_DISCARD;
    ArmPlan plan;
    plan.count = 0;
    plan.temps = target || discard ? 0 : 1;
    ExprParser *p = &plan.parser;
    p->state = s;
    p->cursor = expr;
    expr_next(p);
    const BackendLocal *dst = target ? cached(s, target) : 0;
    char op[2] = {0};
    int increment = 0;
    if (discard) {
        if (expr_is_incdec_text(p->current.text)) {
            increment = 1;
            op[0] = p->current.text[0];
            expr_next(p);
        }
        if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
        dst = cached(s, p->current.text);
        expr_next(p);
        if (!increment) {
            if (expr_is_incdec_text(p->current.text)) increment = 1;
            else if (!expr_is_assignment_operator_text(p->current.text)) return 0;
            if (increment || !names_equal(p->current.text, "=")) {
                op[0] = p->current.text[0];
                if (!precedence(op) || p->current.text[2]) return 0;
            }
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
    const char *out = dst ? arm_cached_reg(s, dst->cached_register) : "x0";
    if (use == ARM_INCREMENT) {
        if (!comparison(root)) return 0;
        op[0] = '+';
    }
    if (op[0]) {
        ArmValue *lhs = node(&plan);
        if (!lhs) return 0;
        lhs->reg = out;
        lhs->type = integer_type(dst->type_text);
        root = binary(&plan, lhs, op, root);
        if (!root) return 0;
    }
    if (branch && !comparison(root)) return 0;
    if (!assign_regs(&plan, root, out)) return 0;
    if (use == ARM_TEST_ONLY) return 1;
    if (lower(s, root, branch, use)) return -1;
    if (!branch) {
        int conversion = dst && root->op[0] != '#' && root->type != integer_type(dst->type_text)
                         ? type_access_size(dst->type_text, 1) : 0;
        if (arm_copy_scalar(s, out, root->reg, conversion)) return -1;
        if (!dst) {
            const char *type = function_return_type(s, s->current_function);
            if ((names_equal(type, "int") || names_equal(type, "unsigned int")) && integer_type(type) == root->type)
                return 2;
        }
    }
    return 1;
}
