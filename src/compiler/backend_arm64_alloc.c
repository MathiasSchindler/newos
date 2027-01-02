/* Register allocation over the finalized control-flow graph. */
#include "backend_arm64.h"

typedef unsigned long long LiveSet;

typedef struct {
    LiveSet id, reads, writes, live;
    size_t branch, first_case, next_case;
    int loop_delta;
    int fallthrough;
    int simple;
} ArmFlow;

typedef struct {
    LiveSet conflicts;
    LiveSet copies;
    unsigned cost;
    int param, index, gp;
} ArmCandidate;

static int eligible(const CompilerIr *ir, const IrInstruction *op) {
    const IrUsage *u = op->usage;
    if (!u || !u->used || u->shadowed || u->address_taken || u->complex_update ||
        compiler_ir_volatile_object(ir, op->name)) return 0;
    return (op->scalar >= IR_I8 && op->scalar <= IR_U64) ||
           (op->scalar == IR_POINTER && !text_contains(op->type, "[") && !text_contains(op->type, "__int128"));
}

static int candidates(BackendState *s, BackendFunctionName *fn, size_t start, size_t end,
                      ArmFlow *flow, ArmCandidate *vars) {
    const CompilerIr *ir = s->ir;
    int count = 0, params = 0, locals = 0, gp = 0;
    for (size_t i = start; i < end && count < 64; ++i) {
        const IrInstruction *op = &ir->instructions[i];
        if (op->op != IR_DECL || (op->storage != IR_PARAM && op->storage != IR_LOCAL)) continue;
        int param = op->storage == IR_PARAM;
        int index = param ? params++ : locals++;
        int incoming = gp;
        if (param && !names_equal(op->type, "double") && !arm_neon_type(op->type))
            gp += arm_small_object(s, op->type) > 8 ? 2 : 1;
        if (index >= 64 || (param && (incoming >= 8 || fn->wide_param_mask)) || !eligible(ir, op)) continue;
        vars[count].param = param;
        vars[count].index = index;
        vars[count].gp = incoming;
        flow[i - start].id = 1ULL << count;
        ++count;
    }
    return count;
}

static void operands(ArmFlow *flow, ArmFlow *at, const IrInstruction *op, size_t start) {
    if (op->op == IR_DECL && op->storage == IR_PARAM) at->writes = at->id;
    const IrOperand *v = op->operands;
    if (!v) return;
    if (op->op == IR_STORE && op->usage) {
        at->writes = flow[op->usage->declaration - start].id;
    } else if (op->op == IR_EVAL && v->declaration && v->next &&
               v->next->token.kind == EXPR_TOKEN_PUNCT && names_equal(v->next->token.text, "=")) {
        at->writes = flow[v->declaration->usage->declaration - start].id;
        v = v->next->next;
    }
    if (at->writes && v && v->next && v->next->token.kind == EXPR_TOKEN_EOF) {
        at->simple = (v->token.kind == EXPR_TOKEN_NUMBER && !v->token.number_is_floating) ||
                     v->token.kind == EXPR_TOKEN_CHAR ||
                     (v->declaration && flow[v->declaration->usage->declaration - start].id);
    }
    for (; v; v = v->next)
        if (v->declaration) at->reads |= flow[v->declaration->usage->declaration - start].id;
}

/* Statement-level edges also cover short blocks, fallthrough cases and
   loop latches. A switch has all its cases and a conservative exit edge. */
static int build_flow(const CompilerIr *ir, size_t start, size_t end, ArmFlow *flow) {
    size_t switches[COMPILER_BACKEND_MAX_SWITCH_DEPTH];
    size_t depth = 0;
    for (size_t i = start; i < end; ++i) {
        const IrInstruction *op = &ir->instructions[i];
        ArmFlow *at = &flow[i - start];
        operands(flow, at, op, start);
        at->fallthrough = op->op != IR_RETURN && op->op != IR_JUMP;
        if (op->op == IR_BRANCH || op->op == IR_JUMP) {
            if (!op->target || op->target->position < start || op->target->position >= end) return -1;
            size_t target = op->target->position - start;
            at->branch = target + 1;
            if (op->target->position <= i) {
                ++flow[target].loop_delta;
                --at[1].loop_delta;
            }
        } else if (starts_with(op->line, "switch ")) {
            if (depth == COMPILER_BACKEND_MAX_SWITCH_DEPTH) return -1;
            switches[depth++] = i - start;
            at->fallthrough = 0;
        } else if (starts_with(op->line, "case ") || names_equal(op->line, "default")) {
            if (!depth) return -1;
            ArmFlow *dispatch = &flow[switches[depth - 1]];
            at->next_case = dispatch->first_case;
            dispatch->first_case = i - start + 1;
        } else if (starts_with(op->line, "endswitch")) {
            if (!depth) return -1;
            flow[switches[--depth]].branch = i - start + 1;
        }
    }
    return depth ? -1 : 0;
}

static LiveSet successors(const ArmFlow *flow, const ArmFlow *at) {
    LiveSet live = at->fallthrough ? at[1].live : 0;
    if (at->branch) live |= flow[at->branch - 1].live;
    for (size_t j = at->first_case; j; j = flow[j - 1].next_case) live |= flow[j - 1].live;
    return live;
}

static void solve(ArmFlow *flow, size_t length) {
    int changed;
    do {
        changed = 0;
        for (size_t i = length; i; --i) {
            ArmFlow *at = &flow[i - 1];
            LiveSet live = at->reads | (successors(flow, at) & ~at->writes);
            if (at->live != live) {
                at->live = live;
                changed = 1;
            }
        }
    } while (changed);
}

static LiveSet interference(BackendState *s, size_t start, size_t end, ArmFlow *flow, ArmCandidate *vars) {
    LiveSet across_calls = 0;
    int loops = 0;
    for (size_t i = start; i < end; ++i) {
        const IrInstruction *op = &s->ir->instructions[i];
        ArmFlow *at = &flow[i - start];
        loops += at->loop_delta;
        LiveSet out = successors(flow, at);
        if (at->simple && !(at->writes & out)) {
            s->arm_dead_stores[i] = 1;
            continue;
        }
        LiveSet touched = at->reads | at->writes;
        LiveSet active = at->live | out | at->writes;
        if (op->calls || op->indirect_call) across_calls |= active;
        /* A copy can share a slot with its source only when the source
           dies here and the two values do not interfere elsewhere. */
        LiveSet move = at->simple && !(at->reads & out) ? touched : 0;
        for (int n = 0; n < 64 && (active >> n); ++n) {
            LiveSet bit = 1ULL << n;
            if (touched & bit) {
                vars[n].cost += 1 + 8 * loops;
                if (move & bit) vars[n].copies |= move & ~bit;
                vars[n].conflicts |= active & ~(move & bit ? move : bit);
            } else if (active & bit) vars[n].conflicts |= touched;
        }
    }
    return across_calls;
}

static void color(BackendFunctionName *fn, ArmCandidate *vars, int count, LiveSet across_calls) {
    LiveSet owners[ARM_SAVED_REGS + ARM_SHORT_REGS] = {0};
    for (;;) {
        int best = -1;
        for (int n = 0; n < count; ++n)
            if (vars[n].cost && (best < 0 || vars[n].cost > vars[best].cost)) best = n;
        if (best < 0) break;
        ArmCandidate *v = &vars[best];
        LiveSet bit = 1ULL << best;
        int slot = -1;
        int limit = fn->arm_scalar_leaf ? ARM_LEAF_REGS : ARM_SAVED_REGS;
        if (!fn->arm_scalar_leaf && !(across_calls & bit)) limit += ARM_SHORT_REGS;
        for (int i = 0; i < limit; ++i) {
            int r = limit > ARM_SAVED_REGS ? (i + ARM_SAVED_REGS) % limit : i;
            if (owners[r] & v->conflicts) continue;
            if (slot < 0) slot = r;
            if (owners[r] & v->copies) { slot = r; break; }
        }
        unsigned cost = v->cost;
        v->cost = 0;
        if (slot < 0) continue;
        if (!fn->arm_scalar_leaf && slot < ARM_SAVED_REGS) {
            if (cost < 3 && slot >= ((fn->arm_reg_count + 1) & ~1)) continue;
            if (slot >= fn->arm_reg_count) fn->arm_reg_count = slot + 1;
        }
        owners[slot] |= bit;
        if (v->param) {
            fn->cached_param_mask |= 1ULL << v->index;
            fn->arm_param_regs[v->gp] = (unsigned char)slot;
        } else {
            fn->cached_local_mask |= 1ULL << v->index;
            fn->arm_local_regs[v->index] = (unsigned char)slot;
        }
    }
}

int arm_allocate_function(BackendState *s, BackendFunctionName *fn, size_t start, size_t end) {
    ArmCandidate vars[64] = {0};
    size_t length = end - start;
    ArmFlow *flow = rt_arena_alloc_array(s->literals, length + 1, sizeof(*flow));
    if (!flow) {
        backend_set_error(s->backend, "out of memory building AArch64 liveness");
        return -1;
    }
    rt_memset(flow, 0, (length + 1) * sizeof(*flow));
    int count = candidates(s, fn, start, end, flow, vars);
    if (!count) return 0;
    if (build_flow(s->ir, start, end, flow)) {
        backend_set_error_with_line(s->backend, "invalid AArch64 control flow in", fn->name);
        return -1;
    }
    solve(flow, length);
    LiveSet across_calls = interference(s, start, end, flow, vars);
    color(fn, vars, count, across_calls);
    return 0;
}
