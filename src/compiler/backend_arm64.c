/* Typed AArch64 emission and register lowering for bounded integer expressions. */
#include "backend_arm64.h"
#include "ir_internal.h"

static const char xregs[][4] = {
    "x0","x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15",
    "x16","x17","x18","x19","x20","x21","x22","x23","x24","x25","x26","x27","x28","x29","x30","sp"
};
static const char cond_names[][3] = {"eq","ne","hs","lo","mi","pl","vs","vc","hi","ls","ge","lt","gt","le"};
/* In ArmOp order. Both the assembler and the register planner use these forms. */
static const struct { char name[6]; unsigned bits; } reg_ops[] = {
    {"add", 0x0b000000U}, {"sub", 0x4b000000U}, {"and", 0x0a000000U}, {"orr", 0x2a000000U},
    {"eor", 0x4a000000U}, {"mul", 0x1b007c00U}, {"udiv", 0x1ac00800U}, {"sdiv", 0x1ac00c00U},
    {"lsl", 0x1ac02000U}, {"lsr", 0x1ac02400U}, {"asr", 0x1ac02800U}, {"umulh", 0x1bc07c00U},
    {"umull", 0x9ba07c00U}, {"madd", 0x1b000000U}, {"msub", 0x1b008000U}, {"cmp", 0x6b00001fU},
    {"mov", 0x2a0003e0U}, {"neg", 0x4b0003e0U}, {"mvn", 0x2a2003e0U},
    {"sxtb", 0x13001c00U}, {"sxth", 0x13003c00U}, {"sxtw", 0x13007c00U},
    {"uxtb", 0x53001c00U}, {"uxth", 0x53003c00U}, {"uxtw", 0x53007c00U},
    {"cset", 0x1a9f07e0U}, {"cinc", 0x1a800400U},
    {"adds", 0x2b000000U}, {"adc", 0x1a000000U}, {"subs", 0x6b000000U},
    {"sbc", 0x5a000000U}, {"sbcs", 0x7a000000U}, {"negs", 0x6b0003e0U},
    {"ngc", 0x5a0003e0U}, {"ror", 0x13800000U},
    {"smull", 0x9b207c00U}, {"smulh", 0x9b407c00U}
};

int arm_binary_opcode(const char *name) {
    for (int op = A64_AND; op <= A64_UMULH; ++op)
        if (names_equal(name, reg_ops[op].name)) return op;
    return -1;
}

static int cached_number(const BackendState *s, int index) {
    static const int leaf[ARM_LEAF_REGS] = {12, 13, 14, 15, 17, 16, 8};
    static const int short_lived[ARM_SHORT_REGS] = {14, 15, 17};
    if (s->arm_scalar_leaf) return leaf[index];
    return index < ARM_SAVED_REGS ? 19 + index : short_lived[index - ARM_SAVED_REGS];
}

const char *arm_cached_reg(const BackendState *state, int index) {
    return xregs[cached_number(state, index)];
}

/* Only the cross-target backend still passes register names. */
int arm_register(const char *name) {
    if (name[0] == 's') return ARM_SP;
    int number = name[1] - '0';
    return name[2] ? number * 10 + name[2] - '0' : number;
}

int arm_condition(const char *name) {
    for (int i = 0; i < A64_ALWAYS; ++i)
        if (names_equal(name, cond_names[i])) return i;
    return -1;
}

static void append(char *line, const char *part) {
    size_t n = rt_strlen(line);
    rt_copy_string(line + n, 96 - n, part);
}

static void append_reg(char *line, int reg, int wide) {
    if (reg == ARM_SP) {
        append(line, "sp");
        return;
    }
    append(line, wide ? "x" : "w");
    append(line, xregs[reg] + 1);
}

static void append_number(char *line, unsigned value) {
    size_t n = rt_strlen(line);
    rt_unsigned_to_string(value, line + n, 96 - n);
}

/* A bit certifies that applying this extension would preserve all 64 bits.
   For example a zero-extended byte also fits a signed 16-bit result. */
enum { S8 = 1, U8 = 2, S16 = 4, U16 = 8, S32 = 16, U32 = 32 };

static unsigned extended(int width) {
    if (width == -1) return S8 | S16 | S32;
    if (width == 1) return U8 | U16 | U32 | S16 | S32;
    if (width == -2) return S16 | S32;
    if (width == 2) return U16 | U32 | S32;
    if (width == -4) return S32;
    return width == 4 ? U32 : 0;
}

void arm_forget_values(BackendState *s) {
    s->arm_facts.valid = 0;
    s->arm_facts.frame_offset = 0;
}

static void define_reg(BackendState *s, unsigned reg, unsigned extension) {
    ArmFacts *facts = &s->arm_facts;
    if (reg == ARM_SP) return;
    if (facts->frame_reg == (int)reg) facts->frame_offset = 0;
    facts->valid |= 1U << reg;
    facts->value[reg] = ++facts->next;
    facts->extension[reg] = (unsigned char)extension;
}

static unsigned known(const ArmFacts *facts, unsigned reg) {
    return facts->valid & (1U << reg) ? facts->extension[reg] : 0;
}

static int same_value(const ArmFacts *facts, unsigned a, unsigned b) {
    if (a == b) return 1;
    return (facts->valid & (1U << a)) && (facts->valid & (1U << b)) && facts->value[a] == facts->value[b];
}

static int machine(BackendState *s, unsigned word) {
    return s->backend->arm_word(s->backend->object_context, word, ARM_FIX_NONE, 0);
}

int arm_fixed(BackendState *s, unsigned opcode, const char *assembly) {
    arm_forget_values(s);
    return s->backend->arm_word ? machine(s, opcode) : emit_instruction(s, assembly);
}

int arm_local_branch(BackendState *s, unsigned opcode, ArmFixup fixup, const char *label, const char *assembly) {
    arm_forget_values(s);
    if (s->backend->arm_word) return s->backend->arm_word(s->backend->object_context, opcode, fixup, label);
    return emit_instruction(s, assembly);
}

unsigned arm_encode_unscaled(int store, int access, unsigned reg, unsigned base, int offset, ArmAddressMode mode) {
    if (offset < -256 || offset > 255) return 0;
    unsigned opcode = arm_memory_opcode(store, access) & ~0x01000000U;
    unsigned update = mode == A64_PRE_INDEX ? 0xc00U : mode == A64_POST_INDEX ? 0x400U : 0;
    return opcode | ((unsigned)offset & 511U) << 12 | update | base << 5 | reg;
}

static int stack_transfer(BackendState *s, int push, int reg) {
    if (!push) define_reg(s, reg, 0);
    if (s->backend->arm_word)
        return machine(s, arm_encode_unscaled(push, 8, reg, ARM_SP, push ? -16 : 16,
                                             push ? A64_PRE_INDEX : A64_POST_INDEX));
    char line[96];
    rt_copy_string(line, sizeof(line), push ? "str " : "ldr ");
    append_reg(line, reg, 1);
    append(line, push ? ", [sp, #-16]!" : ", [sp], #16");
    return emit_instruction(s, line);
}

/* General expression lowering uses x0-x4 and x9-x11 for computation.
   Keep pending operands in x5-x7, separate from physical ABI slots. */
int arm_save_operand(BackendState *s, int reg) {
    int slot = s->arm_temp_depth++;
    if (slot < 3) return arm_regs(s, A64_MOV, 1, 5 + slot, reg, 0, 0);
    return stack_transfer(s, 1, reg);
}

int arm_take_operand(BackendState *s, int scratch) {
    if (!s->arm_temp_depth) {
        backend_set_error(s->backend, "missing AArch64 expression operand");
        return -1;
    }
    if (--s->arm_temp_depth < 3) return 5 + s->arm_temp_depth;
    return stack_transfer(s, 0, scratch) ? -1 : scratch;
}

int arm_push_argument(BackendState *s) {
    return stack_transfer(s, 1, 0);
}

int arm_suspend_operands(BackendState *s) {
    int depth = s->arm_temp_depth;
    if (depth >= 2 && arm_pair(s, 1, 5, 6, ARM_SP, -16, A64_PRE_INDEX)) return -1;
    if ((depth == 1 || depth >= 3) && stack_transfer(s, 1, depth == 1 ? 5 : 7)) return -1;
    s->arm_temp_depth = 0;
    return depth;
}

int arm_resume_operands(BackendState *s, int depth) {
    if (s->arm_temp_depth) {
        backend_set_error(s->backend, "unbalanced AArch64 call operands");
        return -1;
    }
    if ((depth == 1 || depth >= 3) && stack_transfer(s, 0, depth == 1 ? 5 : 7)) return -1;
    if (depth >= 2 && arm_pair(s, 0, 5, 6, ARM_SP, 16, A64_POST_INDEX)) return -1;
    s->arm_temp_depth = depth;
    return 0;
}

int arm_frame_access(BackendState *s, int store, int access, int reg, int offset) {
    if (offset > 256) {
        int scratch = reg == 9 ? 10 : 9;
        if (emit_local_address(s, offset, xregs[scratch])) return -1;
        return arm_memory(s, store, access, reg, scratch, ARM_NO_REG, 0);
    }
    if (store) s->arm_facts.frame_offset = 0;
    else define_reg(s, reg, extended(access));
    if (s->backend->arm_word)
        return machine(s, arm_encode_unscaled(store, access, reg, 29, -offset, A64_OFFSET));
    int size = access < 0 ? -access : access;
    char line[96];
    rt_copy_string(line, sizeof(line), store ? "stur" : "ldur");
    if (!store && access < 0 && size < 8) append(line, "s");
    append(line, size == 1 ? "b " : size == 2 ? "h " : !store && access == -4 ? "w " : " ");
    append_reg(line, reg, !size || size == 8 || (!store && access < 0));
    append(line, ", [x29, #-");
    append_number(line, (unsigned)offset);
    append(line, "]");
    return emit_instruction(s, line);
}

int arm_frame_store(BackendState *s, int src, int offset) {
    return arm_frame_access(s, 1, 8, src, offset);
}

int arm_float(BackendState *s, ArmFloatOp op, unsigned d, unsigned n, unsigned m) {
    if (op == A64_FROM_DOUBLE || op == A64_FCVTZS || op == A64_FCVTZU) define_reg(s, d, 0);
    static const struct { char name[8]; unsigned bits; } ops[] = {
        {"fadd",0x1e602800U}, {"fsub",0x1e603800U}, {"fmul",0x1e600800U}, {"fdiv",0x1e601800U},
        {"fcmp",0x1e602000U}, {"fmov",0x9e670000U}, {"fmov",0x9e660000U},
        {"scvtf",0x9e620000U}, {"ucvtf",0x9e630000U}, {"fcvtzs",0x9e780000U}, {"fcvtzu",0x9e790000U}
    };
    if (s->backend->arm_word) {
        unsigned fields = op == A64_FCMP ? d << 5 | n << 16 : d | n << 5 | m << 16;
        return machine(s, ops[op].bits | fields);
    }
    char line[96];
    rt_copy_string(line, sizeof(line), ops[op].name);
    append(line, op == A64_FROM_DOUBLE || op >= A64_FCVTZS ? " x" : " d");
    append_number(line, d);
    append(line, op == A64_TO_DOUBLE || op == A64_SCVTF || op == A64_UCVTF ? ", x" : ", d");
    append_number(line, n);
    if (op < A64_FCMP) {
        append(line, ", d");
        append_number(line, m);
    }
    return emit_instruction(s, line);
}

/* The atomic lowering convention reserves x1 for the address, x0 for
   the observed value and w6/x5 for exclusive status and replacement. */
int arm_atomic(BackendState *s, ArmAtomicOp op, int width) {
    arm_forget_values(s);
    static const unsigned bits[] = {0x08dffc20U, 0x089ffc20U, 0x085ffc20U, 0x0806fc25U};
    static const char names[][6] = {"ldar", "stlr", "ldaxr", "stlxr"};
    unsigned size = width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3;
    if (s->backend->arm_word) return machine(s, bits[op] | size << 30);
    char line[96];
    rt_copy_string(line, sizeof(line), names[op]);
    append(line, size == 0 ? "b " : size == 1 ? "h " : " ");
    if (op == A64_STLXR) append(line, "w6, ");
    append_reg(line, op == A64_STLXR ? 5 : 0, size == 3);
    append(line, ", [x1]");
    return emit_instruction(s, line);
}

unsigned arm_encode_regs(ArmOp op, int wide, unsigned d, unsigned n, unsigned m, unsigned extra) {
    unsigned sf = wide ? 0x80000000U : 0;
    unsigned dn = d | n << 5;
    unsigned bits = sf | reg_ops[op].bits;
    if (op <= A64_MSUB || op == A64_SMULL || op == A64_SMULH) {
        unsigned ext = (op == A64_ADD || op == A64_SUB) && (d == ARM_SP || n == ARM_SP) ? 0x206000U : 0;
        return bits | ext | m << 16 | extra << 10 | dn;
    }
    if (op == A64_CMP) return bits | d << 5 | n << 16;
    if (op == A64_MOV && (d == ARM_SP || n == ARM_SP)) return sf | 0x11000000U | dn;
    if (op == A64_MOV || op == A64_NEG || op == A64_MVN || op == A64_NEGS || op == A64_NGC)
        return bits | n << 16 | d;
    if (op >= A64_ADDS && op <= A64_SBCS) return bits | m << 16 | dn;
    if (op == A64_CSET) return bits | (extra ^ 1) << 12 | d;
    if (op == A64_CINC) return bits | n << 16 | (extra ^ 1) << 12 | dn;
    return bits | (wide ? 1U << 22 : 0) | dn;
}

int arm_regs(BackendState *s, ArmOp op, int wide, int d, int n, int m, unsigned extra) {
    ArmFacts *facts = &s->arm_facts;
    if (op != A64_CMP && d != ARM_SP) {
        unsigned input = known(facts, n);
        unsigned result = wide ? 0 : U32;
        if (op >= A64_SXTB && op <= A64_UXTW) {
            static const int widths[] = {-1, -2, -4, 1, 2, 4};
            result = extended(widths[op - A64_SXTB]);
            if ((input & result) == result) {
                op = A64_MOV;
                wide = 1;
            }
        } else if (op == A64_CSET) {
            result = extended(1) | S8;
        } else if (op == A64_UMULL) {
            result = 0;
        }
        if (op == A64_MOV && n != ARM_SP && (wide || (input & U32))) {
            if (same_value(facts, d, n)) return 0;
            if (!(facts->valid & (1U << n))) define_reg(s, n, 0);
            define_reg(s, d, input);
            facts->value[d] = facts->value[n];
        } else define_reg(s, d, result);
    }
    if (s->backend->arm_word) return machine(s, arm_encode_regs(op, wide, d, n, m, extra));
    char line[96];
    rt_copy_string(line, sizeof(line), reg_ops[op].name);
    append(line, " ");
    if (op == A64_SBCS && d == 31) append(line, "xzr");
    else append_reg(line, d, wide);
    append(line, ", ");
    int long_mul = op == A64_UMULL || op == A64_SMULL;
    if (op != A64_CSET) append_reg(line, n, wide && !long_mul && (op < A64_SXTB || op > A64_UXTW));
    if (op <= A64_MSUB || (op >= A64_ADDS && op <= A64_SBCS) || op == A64_SMULL || op == A64_SMULH) {
        append(line, ", ");
        append_reg(line, m, wide && !long_mul);
        if (op == A64_MADD || op == A64_MSUB) {
            append(line, ", ");
            append_reg(line, extra, wide);
        } else if (extra) {
            append(line, ", lsl #");
            append_number(line, extra);
        }
    } else if (op == A64_CINC || op == A64_CSET) {
        if (op == A64_CINC) append(line, ", ");
        append(line, cond_names[extra]);
    }
    return emit_instruction(s, line);
}

/* The backend emits contiguous (possibly rotated) full-register masks. */
static int logical_mask(unsigned long long mask, unsigned width, unsigned *fields) {
    unsigned long long full = width == 64 ? ~0ULL : 0xffffffffULL;
    if (!mask || mask >= full) return -1;
    for (unsigned shift = 0; shift < width; ++shift) {
        if (!(mask & (mask + 1))) {
            unsigned ones = 0;
            while (mask) { ++ones; mask >>= 1; }
            *fields = (width == 64 ? 1U << 22 : 0) | (((width - shift) % width) << 16) | ((ones - 1) << 10);
            return 0;
        }
        mask = (mask >> 1) | ((mask & 1) << (width - 1));
    }
    return -1;
}

unsigned arm_encode_immediate(ArmOp op, int wide, unsigned d, unsigned n, unsigned long long value) {
    unsigned width = wide ? 64 : 32;
    unsigned sf = wide ? 0x80000000U : 0;
    if (op == A64_ADD || op == A64_SUB || op == A64_CMP) {
        if (value > 4095) return 0;
        if (op == A64_CMP) return sf | 0x7100001fU | (unsigned)value << 10 | d << 5;
        return sf | (op == A64_ADD ? 0x11000000U : 0x51000000U) | (unsigned)value << 10 | n << 5 | d;
    }
    if (op == A64_AND) {
        unsigned fields;
        if (logical_mask(value, width, &fields)) return 0;
        return sf | 0x12000000U | fields | n << 5 | d;
    }
    if (op == A64_ROR && value < width)
        return (wide ? 0x93c00000U : 0x13800000U) | n << 16 | (unsigned)value << 10 | n << 5 | d;
    if (value >= width || (op != A64_LSL && op != A64_LSR && op != A64_ASR)) return 0;
    unsigned r = (unsigned)value, top = width - 1;
    if (op == A64_LSL) { top -= r; r = (width - r) % width; }
    return (wide ? 0x80400000U : 0) | (op == A64_ASR ? 0x13000000U : 0x53000000U) |
           r << 16 | top << 10 | n << 5 | d;
}

int arm_immediate(BackendState *s, ArmOp op, int wide, int d, int n, unsigned value) {
    if (op != A64_CMP) {
        unsigned result = wide ? 0 : U32;
        if (op == A64_AND) result = extended(value <= 255 ? 1 : value <= 65535 ? 2 : 4);
        define_reg(s, d, result);
    }
    if (s->backend->arm_word) return machine(s, arm_encode_immediate(op, wide, d, n, value));
    char line[96];
    rt_copy_string(line, sizeof(line), reg_ops[op].name);
    append(line, " ");
    append_reg(line, d, wide);
    if (op != A64_CMP) {
        append(line, ", ");
        append_reg(line, n, wide);
    }
    append(line, ", #");
    append_number(line, value);
    return emit_instruction(s, line);
}

int arm_constant(BackendState *s, int d, unsigned long long value) {
    unsigned result = value <= 255 ? extended(1) : value <= 65535 ? extended(2) : value <= 0xffffffffULL ? U32 : 0;
    if (value <= 0x7fffffffULL || value >= 0xffffffff80000000ULL) result |= S32;
    define_reg(s, d, result);
    unsigned zeros = 0, ones = 0;
    for (unsigned shift = 0; shift < 64; shift += 16) {
        unsigned part = (unsigned)(value >> shift) & 65535;
        zeros += part == 0;
        ones += part == 65535;
    }
    int invert = ones > zeros;
    int started = 0;
    for (unsigned shift = 0; shift < 64; shift += 16) {
        unsigned part = (unsigned)(value >> shift) & 65535;
        if (part == (invert ? 65535U : 0U) && (started || (zeros != 4 && ones != 4))) continue;
        if (invert && !started) part ^= 65535U;
        if (s->backend->arm_word) {
            if (machine(s, (started ? 0xf2800000U : invert ? 0x92800000U : 0xd2800000U) | (shift / 16) << 21 |
                        part << 5 | (unsigned)d)) return -1;
        } else {
            char line[96];
            rt_copy_string(line, sizeof(line), started ? "movk " : invert ? "movn " : "movz ");
            append_reg(line, d, 1);
            append(line, ", #");
            append_number(line, part);
            if (shift) {
                append(line, ", lsl #");
                append_number(line, shift);
            }
            if (emit_instruction(s, line)) return -1;
        }
        started = 1;
    }
    return 0;
}

unsigned arm_memory_opcode(int store, int access) {
    unsigned size = access < 0 ? -access : access;
    unsigned scale = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
    unsigned code = store ? 0x39000000U : access < 0 && scale != 3 ? 0x39800000U : 0x39400000U;
    return code | scale << 30;
}

static int memory_access(BackendState *s, int store, int access, int d, int base, int index,
                         unsigned offset, int explicit_offset) {
    if (store) s->arm_facts.frame_offset = 0;
    else define_reg(s, d, extended(access));
    unsigned opcode = arm_memory_opcode(store, access);
    unsigned scale = opcode >> 30;
    if (s->backend->arm_word) {
        if (index != ARM_NO_REG) {
            opcode = (opcode & ~0x01000000U) | 0x00206800U | (scale ? 0x1000U : 0) | (unsigned)index << 16;
        } else {
            if ((offset & ((1U << scale) - 1)) || (offset >> scale) > 4095) return machine(s, 0);
            opcode |= (offset >> scale) << 10;
        }
        return machine(s, opcode | (unsigned)base << 5 | (unsigned)d);
    }
    char line[96];
    const char *op = store ? (scale == 0 ? "strb " : scale == 1 ? "strh " : "str ") :
        access == -1 ? "ldrsb " : access == -2 ? "ldrsh " : access == -4 ? "ldrsw " :
        scale == 0 ? "ldrb " : scale == 1 ? "ldrh " : "ldr ";
    rt_copy_string(line, sizeof(line), op);
    if (d == ARM_ZR) append(line, scale == 3 ? "xzr" : "wzr");
    else append_reg(line, d, scale == 3 || (!store && access < 0));
    append(line, ", [");
    append_reg(line, base, 1);
    if (index != ARM_NO_REG) {
        append(line, ", ");
        append_reg(line, index, 1);
        if (scale) {
            append(line, ", lsl #");
            append_number(line, scale);
        }
    } else if (offset || explicit_offset) {
        append(line, ", #");
        append_number(line, offset);
    }
    append(line, "]");
    return emit_instruction(s, line);
}

int arm_memory(BackendState *s, int store, int access, int d, int base, int index, unsigned offset) {
    return memory_access(s, store, access, d, base, index, offset, 0);
}

unsigned arm_encode_pair(int store, unsigned first, unsigned second, unsigned base, int offset, ArmAddressMode mode, int vector) {
    int width = vector ? 16 : 8;
    if (offset % width || offset < -64 * width || offset >= 64 * width) return 0;
    unsigned code = mode == A64_PRE_INDEX ? 0xa9800000U : mode == A64_POST_INDEX ? 0xa8800000U : 0xa9000000U;
    return code | (vector ? 1U << 26 : 0) | (store ? 0 : 1U << 22) | ((unsigned)(offset / width) & 127) << 15 |
           second << 10 | base << 5 | first;
}

static void vector_reg_name(char *line, const char *shape, unsigned reg);

static int pair_transfer(BackendState *s, int store, int first, int second, int base,
                         int offset, ArmAddressMode mode, int vector) {
    arm_forget_values(s);
    if (s->backend->arm_word) return machine(s, arm_encode_pair(store, first, second, base, offset, mode, vector));
    char line[96];
    rt_copy_string(line, sizeof(line), store ? "stp " : "ldp ");
    if (vector) vector_reg_name(line, "q", first);
    else if (first == ARM_ZR) append(line, "xzr");
    else append_reg(line, first, 1);
    append(line, ", ");
    if (vector) vector_reg_name(line, "q", second);
    else if (second == ARM_ZR) append(line, "xzr");
    else append_reg(line, second, 1);
    append(line, ", [");
    append_reg(line, base, 1);
    if (mode == A64_POST_INDEX) append(line, "]");
    if (offset || mode != A64_OFFSET) {
        append(line, offset < 0 ? ", #-" : ", #");
        append_number(line, offset < 0 ? 0U - (unsigned)offset : (unsigned)offset);
    }
    if (mode != A64_POST_INDEX) append(line, mode == A64_PRE_INDEX ? "]!" : "]");
    return emit_instruction(s, line);
}

int arm_pair(BackendState *s, int store, int first, int second, int base, int offset, ArmAddressMode mode) {
    return pair_transfer(s, store, first, second, base, offset, mode, 0);
}

/* Copy or clear exactly bytes, including unaligned tails. x9-x11 and
   q16-q19 are scratch; post-indexing advances the address registers. */
int arm_bulk(BackendState *s, int bytes, int dst, int src) {
    int copy = src != ARM_NO_REG;
    int lo = copy ? 10 : ARM_ZR, hi = copy ? 11 : ARM_ZR;
    int offset = 0;
    if (bytes >= 256 && !(s->ir->disabled_optimizations & COMPILER_DISABLE_VECTORIZE)) {
        if ((!copy && arm_vector(s, V_MOVI, 16, 0, 0)) ||
            arm_constant(s, 9, (unsigned)bytes / 64) || emit_line(s, "4:")) return -1;
        if (copy && (pair_transfer(s, 0, 18, 19, src, 32, A64_OFFSET, 1) ||
                     pair_transfer(s, 0, 16, 17, src, 64, A64_POST_INDEX, 1))) return -1;
        if (pair_transfer(s, 1, copy ? 18 : 16, copy ? 19 : 16, dst, 32, A64_OFFSET, 1) ||
            pair_transfer(s, 1, 16, copy ? 17 : 16, dst, 64, A64_POST_INDEX, 1) ||
            arm_immediate(s, A64_SUB, 1, 9, 9, 1) ||
            arm_local_branch(s, 0xb5000009U, ARM_FIX_BRANCH19, "4b", "cbnz x9, 4b")) return -1;
        bytes %= 64;
    } else if (bytes > (copy ? 48 : 80)) {
        if (arm_constant(s, 9, (unsigned)bytes / 32) || emit_line(s, "4:")) return -1;
        for (int i = 0; i < 2; ++i) {
            if ((copy && arm_pair(s, 0, lo, hi, src, 16, A64_POST_INDEX)) ||
                arm_pair(s, 1, lo, hi, dst, 16, A64_POST_INDEX)) return -1;
        }
        if (arm_immediate(s, A64_SUB, 1, 9, 9, 1) ||
            arm_local_branch(s, 0xb5000009U, ARM_FIX_BRANCH19, "4b", "cbnz x9, 4b")) return -1;
        bytes %= 32;
    }
    for (; bytes >= 16; bytes -= 16, offset += 16) {
        if ((copy && arm_pair(s, 0, lo, hi, src, offset, A64_OFFSET)) ||
            arm_pair(s, 1, lo, hi, dst, offset, A64_OFFSET)) return -1;
    }
    for (int width = 8; width; width /= 2) {
        if (!(bytes & width)) continue;
        if ((copy && arm_memory(s, 0, width, lo, src, ARM_NO_REG, offset)) ||
            arm_memory(s, 1, width, lo, dst, ARM_NO_REG, offset)) return -1;
        offset += width;
    }
    return 0;
}

static int copy_reg(BackendState *s, int dst, int src, int width) {
    if (!width && dst == src) return 0;
    if (width == 1 || width == -1 || width == 2 || width == -2) {
        ArmOp op = width == 1 ? A64_UXTB : width == -1 ? A64_SXTB : width == 2 ? A64_UXTH : A64_SXTH;
        return arm_regs(s, op, width < 0, dst, src, 0, 0);
    }
    return arm_regs(s, width == -4 ? A64_SXTW : A64_MOV, width != 4, dst, src, 0, 0);
}

int arm_local_access(BackendState *s, int store, int access, int reg, const BackendLocal *local) {
    ArmFacts *facts = &s->arm_facts;
    int reusable = !compiler_ir_mentions_volatile(s->ir, local->name) && local->offset > 0 && local->offset <= 256;
    if (reusable && facts->frame_offset == local->offset && facts->frame_access == access) {
        if (!store) return copy_reg(s, reg, facts->frame_reg, access);
        if (same_value(facts, reg, facts->frame_reg)) return 0;
    }
    if (arm_frame_access(s, store, access, reg, local->offset)) return -1;
    if (reusable) {
        facts->frame_offset = local->offset;
        facts->frame_access = access;
        facts->frame_reg = reg;
    }
    return 0;
}

int arm_copy_scalar(BackendState *state, const char *dst, const char *src, int width) {
    return copy_reg(state, arm_register(dst), arm_register(src), width);
}

static int branch_word(BackendState *s, unsigned word, ArmFixup fixup, const char *label) {
    char scoped[128];
    write_label_name(s, scoped, sizeof(scoped), label);
    return s->backend->arm_word(s->backend->object_context, word, fixup, scoped);
}

int arm_branch(BackendState *s, ArmCondition cond, const char *label) {
    arm_forget_values(s);
    if (s->backend->arm_word) {
        if (cond == A64_ALWAYS) return branch_word(s, 0x14000000U, ARM_FIX_BRANCH26, label);
        return branch_word(s, 0x54000000U | (unsigned)cond, ARM_FIX_BRANCH19, label);
    }
    char op[8] = "b";
    if (cond != A64_ALWAYS) {
        op[1] = '.';
        rt_copy_string(op + 2, sizeof(op) - 2, cond_names[cond]);
    }
    return emit_jump_to_label(s, op, label);
}

int arm_call(BackendState *s, const char *symbol) {
    arm_forget_values(s);
    if (s->backend->arm_word)
        return s->backend->arm_word(s->backend->object_context, 0x94000000U, ARM_FIX_CALL, symbol);
    char line[COMPILER_IR_NAME_CAPACITY + 4] = "bl ";
    rt_copy_string(line + 3, sizeof(line) - 3, symbol);
    return emit_instruction(s, line);
}

int arm_global_address(BackendState *s, int d, const char *symbol, int indirect) {
    define_reg(s, d, 0);
    CompilerBackend *b = s->backend;
    if (b->arm_word) {
        if (b->arm_word(b->object_context, 0x90000000U | (unsigned)d,
                        indirect ? ARM_FIX_GOT : ARM_FIX_PAGE, symbol)) return -1;
        return b->arm_word(b->object_context, (indirect ? 0xf9400000U : 0x91000000U) |
                           (unsigned)d << 5 | (unsigned)d, indirect ? ARM_FIX_GOTOFF : ARM_FIX_PAGEOFF, symbol);
    }
    int darwin = backend_is_darwin(s);
    char line[COMPILER_IR_NAME_CAPACITY + 48] = "adrp ";
    append_reg(line, d, 1);
    append(line, ", ");
    size_t pos = rt_strlen(line);
    rt_copy_string(line + pos, sizeof(line) - pos, symbol);
    pos = rt_strlen(line);
    if (darwin) rt_copy_string(line + pos, sizeof(line) - pos, indirect ? "@GOTPAGE" : "@PAGE");
    if (emit_instruction(s, line)) return -1;
    rt_copy_string(line, sizeof(line), indirect ? "ldr " : "add ");
    append_reg(line, d, 1);
    append(line, indirect ? ", [" : ", ");
    append_reg(line, d, 1);
    append(line, darwin ? ", " : ", :lo12:");
    pos = rt_strlen(line);
    rt_copy_string(line + pos, sizeof(line) - pos, symbol);
    pos = rt_strlen(line);
    if (darwin) rt_copy_string(line + pos, sizeof(line) - pos, indirect ? "@GOTPAGEOFF]" : "@PAGEOFF");
    return emit_instruction(s, line);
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

static int stack_access(BackendState *state, int store, int bytes, int reg, int offset) {
    if (offset > 32760) {
        if (emit_aarch64_offset_address(state, "x10", "sp", offset, "x11")) return -1;
        return arm_memory(state, store, bytes, reg, 10, ARM_NO_REG, 0);
    }
    return memory_access(state, store, bytes, reg, ARM_SP, ARM_NO_REG, offset, 1);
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
    if (bytes == 12 && arm_memory(state, 0, 4, 1, 0, ARM_NO_REG, 8)) return -1;
    if (bytes == 16) return arm_pair(state, 0, 0, 1, 0, 0, A64_OFFSET);
    return arm_memory(state, 0, bytes >= 8 ? 8 : 4, 0, 0, ARM_NO_REG, 0);
}

int arm_save_result(BackendState *state, const char *type, int count) {
    if (backend_is_aarch64(state) && arm_neon_type(type)) {
        if (stack_access(state, 0, 8, 9, (count - 1) * 16)) return -1;
        return arm_vector(state, V_STR, 0, 9, 0);
    }
    int bytes = arm_small_object(state, type);
    if (!bytes) return 0;
    if (stack_access(state, 0, 8, 9, (count - 1) * 16)) return -1;
    if (bytes == 12 && arm_memory(state, 1, 4, 1, 9, ARM_NO_REG, 8)) return -1;
    if (bytes == 16) return arm_pair(state, 1, 0, 1, 9, 0, A64_OFFSET);
    return arm_memory(state, 1, bytes >= 8 ? 8 : 4, 0, 9, ARM_NO_REG, 0);
}

/* Expression evaluation stages values in reverse order in 16-byte slots.
   Spill overflow arguments below that area so no unread argument is lost. */
int arm_move_arguments(BackendState *s, int *count, unsigned long long doubles, const int *sizes, int hidden) {
    int gp = 0, fp = 0, bytes = 0;
    int regs[32], offsets[32];
    for (int i = 0; i < *count; ++i) {
        int is_fp = (doubles >> i) & 1U;
        /* A pair which does not fit entirely in GPRs starts on the stack. */
        if (i >= hidden && !is_fp && sizes[i] > 8 && gp == 7) ++gp;
        regs[i] = i < hidden ? 8 : is_fp ? fp++ : gp++;
        if (i >= hidden && regs[i] >= 8) {
            if (is_fp && sizes[i] == 16) {
                backend_set_error(s->backend, "stack-passed AArch64 vector argument is not supported");
                return -1;
            }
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
        if (arm_constant(s, 9, bytes) || arm_regs(s, A64_SUB, 1, ARM_SP, ARM_SP, 9, 0)) return -1;
    } else if (bytes) {
        if (arm_immediate(s, A64_SUB, 1, ARM_SP, ARM_SP, bytes)) return -1;
    }
    for (int i = hidden; i < *count; ++i) {
        if (sizes[i] >= 0) continue;
        int source = bytes + (*count - 1 - i) * 16;
        if (emit_aarch64_offset_address(s, "x0", "sp", copy, "x9") ||
            stack_access(s, 0, 8, 12, source) ||
            arm_regs(s, A64_MOV, 1, 13, 0, 0, 0) || arm_bulk(s, -sizes[i], 13, 12) ||
            stack_access(s, 1, 8, 0, source)) return -1;
        copy += (15 - sizes[i]) & ~15;
    }
    for (int i = 0; i < *count; ++i) {
        int is_fp = (doubles >> i) & 1U;
        int reg = regs[i] >= 0 && !is_fp ? regs[i] : 9;
        if (is_fp && sizes[i] == 16) {
            int offset = bytes + (*count - 1 - i) * 16;
            if (emit_aarch64_offset_address(s, "x9", "sp", offset, "x10") ||
                arm_vector(s, V_LDR, regs[i], 9, 0)) return -1;
            continue;
        }
        if (stack_access(s, 0, 8, reg, bytes + (*count - 1 - i) * 16)) return -1;
        if (regs[i] < 0) {
            if (stack_access(s, 1, sizes[i] < 0 ? 8 : sizes[i], 9, offsets[i])) return -1;
        } else if (is_fp) {
            if (arm_float(s, A64_TO_DOUBLE, regs[i], 9, 0)) return -1;
        }
    }
    *count += bytes / 16;
    return 0;
}

typedef struct ArmValue {
    int reg;
    int base;
    const BackendLocal *frame;
    IrIntegerType type;
    unsigned int literal;
    int load;
    int cast_width;
    int low_word;
    int reuse_rhs;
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
    v->reg = ARM_NO_REG;
    return v;
}

static const BackendLocal *cached(BackendState *state, const char *name) {
    int i = find_local(state, name);
    return i >= 0 && state->locals[i].cached_register >= 0 ? &state->locals[i] : 0;
}

static IrIntegerType integer_type(const char *type) {
    if (text_contains(type, "char") || text_contains(type, "short")) return IR_INT;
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
    if (lhs->op[0] == '#' && rhs->op[0] == '#') {
        IrInteger a = {lhs->literal, lhs->type}, b = {rhs->literal, rhs->type}, result;
        if (!ir_apply_binary_op(op, a, b, &result) && (unsigned long long)result.value <= 0xffffffffULL) {
            lhs->literal = (unsigned)result.value;
            lhs->type = result.type;
            return lhs;
        }
    }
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

/* The general expression path normally materializes the base in x0.
   For a terminal member or subscript use the cached base directly. */
int arm_cached_access(ExprParser *p, const char *name, int *address_width) {
    BackendState *s = p->state;
    const BackendLocal *ptr = cached(s, name);
    if (!ptr || ptr->pointer_depth != 1) return 0;
    ExprParser probe = *p;
    int base = cached_number(s, ptr->cached_register);
    int access, offset = 0, index = ARM_NO_REG;
    if (expr_match_punct(&probe, "->")) {
        const char *type = ptr->type_text;
        do {
            int part;
            if (probe.current.kind != EXPR_TOKEN_IDENTIFIER ||
                lookup_aggregate_member(s, type, probe.current.text, &part, &type) ||
                part < 0 || part > 4095 - offset) return 0;
            offset += part;
            expr_next(&probe);
        } while (expr_match_punct(&probe, "."));
        if (text_contains(type, "[") || text_contains(type, "__int128") ||
            (!text_contains(type, "*") && text_contains(type, ":"))) return 0;
        access = type_access_size(type, 1);
    } else if (expr_match_punct(&probe, "[")) {
        IrIntegerType type;
        access = element_access(ptr, &type);
        if (!access) return 0;
        if (probe.current.kind == EXPR_TOKEN_IDENTIFIER) {
            const BackendLocal *sub = cached(s, probe.current.text);
            if (!sub || sub->pointer_depth) return 0;
            index = cached_number(s, sub->cached_register);
        } else if (probe.current.kind == EXPR_TOKEN_NUMBER && !probe.current.number_is_floating &&
                   (unsigned long long)probe.current.number_value < 4096) {
            offset = (int)probe.current.number_value * (access < 0 ? -access : access);
        } else return 0;
        expr_next(&probe);
        if (!expr_match_punct(&probe, "]")) return 0;
    } else return 0;
    if (probe.current.kind == EXPR_TOKEN_PUNCT &&
        (expr_is_index_or_arrow_text(probe.current.text) || expr_is_incdec_text(probe.current.text) ||
         names_equal(probe.current.text, ".") || names_equal(probe.current.text, "("))) return 0;
    int width = !access ? 8 : access < 0 ? -access : access;
    if (width > 8 || offset % width) return 0;
    if (!address_width) {
        if (arm_memory(s, 0, access, 0, base, index, offset)) return -1;
    } else {
        *address_width = access;
        if (index == ARM_NO_REG) {
            if (emit_aarch64_offset_address(s, "x0", xregs[base], offset, "x9")) return -1;
        } else if (arm_regs(s, A64_ADD, 1, 0, base, index, width == 8 ? 3 : width == 4 ? 2 : width == 2 ? 1 : 0))
            return -1;
    }
    *p = probe;
    return 1;
}

/* Only fold a complete scalar pointer update. A subscript or member
   suffix instead updates the selected object, not the base pointer. */
static int cursor_operand(ExprParser *p, int *base, int *offset, ArmAddressMode *mode) {
    int prefix = p->current.kind == EXPR_TOKEN_PUNCT && expr_is_incdec_text(p->current.text);
    int sign = p->current.text[0] == '-' ? -1 : 1;
    if (prefix) expr_next(p);
    if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
    const BackendLocal *ptr = cached(p->state, p->current.text);
    IrIntegerType type;
    int width = ptr ? element_access(ptr, &type) : 0;
    if (!width) return 0;
    expr_next(p);
    if (!prefix) {
        if (p->current.kind != EXPR_TOKEN_PUNCT || !expr_is_incdec_text(p->current.text)) return 0;
        sign = p->current.text[0] == '-' ? -1 : 1;
        expr_next(p);
    }
    if (p->current.kind == EXPR_TOKEN_PUNCT &&
        (expr_is_index_or_arrow_text(p->current.text) || names_equal(p->current.text, "("))) return 0;
    *base = cached_number(p->state, ptr->cached_register);
    *offset = sign * (width < 0 ? -width : width);
    *mode = prefix ? A64_PRE_INDEX : A64_POST_INDEX;
    return width;
}

static int cursor_memory(BackendState *s, int store, int access, int reg, int base, int offset, ArmAddressMode mode) {
    define_reg(s, base, 0);
    if (store) s->arm_facts.frame_offset = 0;
    else define_reg(s, reg, extended(access));
    if (s->backend->arm_word)
        return machine(s, arm_encode_unscaled(store, access, reg, base, offset, mode));
    int width = access < 0 ? -access : access;
    char line[96];
    rt_copy_string(line, sizeof(line), store ? "str" : "ldr");
    if (!store && access < 0) append(line, "s");
    append(line, width == 1 ? "b " : width == 2 ? "h " : !store && access == -4 ? "w " : " ");
    append_reg(line, reg, width == 8 || (!store && access < 0));
    append(line, ", [");
    append_reg(line, base, 1);
    if (mode == A64_POST_INDEX) append(line, "]");
    append(line, offset < 0 ? ", #-" : ", #");
    append_number(line, width);
    if (mode == A64_PRE_INDEX) append(line, "]!");
    return emit_instruction(s, line);
}

int arm_load_cursor(ExprParser *p) {
    ExprParser probe = *p;
    int base, offset;
    ArmAddressMode mode;
    int access = cursor_operand(&probe, &base, &offset, &mode);
    if (!access) return 0;
    if (cursor_memory(p->state, 0, access, 0, base, offset, mode)) return -1;
    *p = probe;
    return 1;
}

static int scalar_local(const BackendLocal *local) {
    const char *t = local->type_text;
    return !local->static_storage && !local->is_array && !local->pointer_depth &&
           (names_equal(t, "char") || names_equal(t, "signed char") || names_equal(t, "unsigned char") ||
            names_equal(t, "short") || names_equal(t, "unsigned short") ||
            names_equal(t, "int") || names_equal(t, "unsigned int") ||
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
    v->base = cached_number(p->state, local->cached_register);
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
        if (p->current.kind == EXPR_TOKEN_CHAR) {
            v->literal = (unsigned)p->current.number_value;
            v->op[0] = '#';
            v->type = IR_INT;
            expr_next(p);
        } else if (p->current.kind == EXPR_TOKEN_NUMBER && !p->current.number_is_floating &&
            (unsigned long long)p->current.number_value <= 0xffffffffULL) {
            v->literal = (unsigned int)p->current.number_value;
            v->op[0] = '#';
            int wide = text_contains(p->current.text, "l") || text_contains(p->current.text, "L") ||
                       (!p->current.number_is_unsigned && v->literal > 0x7fffffffU);
            v->type = p->current.number_is_unsigned ? (wide ? IR_ULONG : IR_UINT) : (wide ? IR_LONG : IR_INT);
            expr_next(p);
        } else if (p->current.kind == EXPR_TOKEN_IDENTIFIER && names_equal(p->current.text, "sizeof")) {
            expr_next(p);
            if (!expr_match_punct(p, "(") || p->current.kind != EXPR_TOKEN_IDENTIFIER ||
                find_local(p->state, p->current.text) >= 0) return 0;
            const char *alias = backend_alias_type(p->state, p->current.text);
            if (!alias || text_contains(alias, "[") || text_contains(alias, ":")) return 0;
            long long bytes = type_storage_bytes_text(p->state, alias);
            if (bytes <= 0 || bytes > 16) return 0;
            expr_next(p);
            if (!expr_match_punct(p, ")")) return 0;
            v->literal = (unsigned)bytes;
            v->op[0] = '#';
            v->type = IR_ULONG;
        } else if (p->current.kind == EXPR_TOKEN_IDENTIFIER) {
            int index = find_local(p->state, p->current.text);
            if (index < 0) return 0;
            const BackendLocal *local = &p->state->locals[index];
            if (local->cached_register >= 0) v->reg = cached_number(p->state, local->cached_register);
            else if (scalar_local(local) && !compiler_ir_mentions_volatile(p->state->ir, local->name))
                v->frame = local;
            else return 0;
            v->type = integer_type(local->type_text);
            expr_next(p);
            if (local->pointer_depth) {
                v->load = element_access(local, &v->type);
                if (!v->load || !expr_match_punct(p, "[")) return 0;
                v->base = v->reg;
                v->reg = ARM_NO_REG;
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
    if (v->op[0] == '/' || v->op[0] == '%') {
        unsigned d = v->rhs->literal;
        /* A large 64-bit remainder otherwise materializes both a four-part
           reciprocal and the original divisor before MSUB. */
        if (v->op[0] == '%' && v->type >= IR_LONG && d >= 65536 && (d & (d - 1))) return 0;
        return d != 0;
    }
    return v->rhs->literal < 4096 && (prec == 4 || prec == 5 || prec == 7);
}

static int fuse_product(const ArmValue *v) {
    return v->op[0] == '+' && v->lhs->op[0] == '*' && v->type == v->lhs->type && !immediate_rhs(v);
}

static int immediate_index(const ArmValue *v) {
    return v->op[0] == '#' && v->literal < 4096;
}

/* Plans contain only side-effect-free expressions. Pointer bases must
   already be cached (volatile or escaped bases are not eligible). */
static int same_load(const ArmValue *a, const ArmValue *b) {
    if (!a || !b || !a->load || a->load != b->load || a->base != b->base) return 0;
    const ArmValue *x = a->rhs, *y = b->rhs;
    if (x->op[0] == '#' && y->op[0] == '#') return x->literal == y->literal;
    return x->reg != ARM_NO_REG && x->reg == y->reg;
}

/* Allocate the operands before emission. A subtree's scratch registers
   become available again as soon as its parent consumes the result. */
static int assign_regs(ArmPlan *plan, ArmValue *v, int dest) {
    if (v->reg != ARM_NO_REG) return 1;
    int first = plan->temps;
    if (v->lhs && !v->load) {
        if (v->rhs && v->lhs->type < IR_LONG && v->rhs->type < IR_LONG) {
            v->lhs->low_word = 1;
            v->rhs->low_word = 1;
        } else if (!v->rhs && (v->op[0] == 'C' ? v->cast_width != 0 : v->lhs->type < IR_LONG)) {
            v->lhs->low_word = 1;
        }
        v->reuse_rhs = same_load(v->lhs, v->rhs);
    }
    if (v->op[0] == 'C' && dest != ARM_NO_REG) {
        if (!assign_regs(plan, v->lhs, dest)) return 0;
    } else if (fuse_product(v)) {
        if (!assign_regs(plan, v->lhs->lhs, ARM_NO_REG) || !assign_regs(plan, v->lhs->rhs, ARM_NO_REG)) return 0;
        v->lhs->reg = 11;
    } else if (v->lhs && !assign_regs(plan, v->lhs, ARM_NO_REG)) return 0;
    if (v->reuse_rhs) v->rhs->reg = v->lhs->reg;
    else if (v->rhs && !(v->load ? immediate_index(v->rhs) : immediate_rhs(v)) &&
             !assign_regs(plan, v->rhs, ARM_NO_REG)) return 0;
    plan->temps = first;
    if (dest != ARM_NO_REG) v->reg = dest;
    else {
        if (plan->temps >= 8) return 0;
        v->reg = plan->temps++;
    }
    return 1;
}

static ArmCondition condition(const char *op, int uns, int invert) {
    if (names_equal(op, "==")) return invert ? A64_NE : A64_EQ;
    if (names_equal(op, "!=")) return invert ? A64_EQ : A64_NE;
    int less = op[0] == '<';
    int inclusive = op[1] == '=';
    if (invert) { less = !less; inclusive = !inclusive; }
    if (less) return uns ? (inclusive ? A64_LS : A64_LO) : (inclusive ? A64_LE : A64_LT);
    return uns ? (inclusive ? A64_HS : A64_HI) : (inclusive ? A64_GE : A64_GT);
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
    int base = v->rhs->reg;
    if (power != factor) {
        if (arm_regs(s, factor < power ? A64_SUB : A64_ADD, wide, v->lhs->reg, base, x->reg, 0)) return -1;
        base = v->lhs->reg;
    }
    return arm_regs(s, A64_ADD, wide, v->reg, base, x->reg, shift) ? -1 : 1;
}

/* For d in [2^k,2^(k+1)), a rounded-up reciprocal with width+k bits
   suffices when its error is at most 2^k. Otherwise use one more bit
   and fold the implicit high bit into an overflow-free average. */
static unsigned long long reciprocal(unsigned d, unsigned k, int wide, int *extra) {
    unsigned long long magic;
    unsigned long long residue;
    if (wide) {
        /* Non-powers of two never divide 2^64 exactly. Extend the
           quotient k bits without depending on host 128-bit arithmetic. */
        magic = ~0ULL / d;
        residue = ~0ULL % d + 1;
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
    if (!extra) return wide ? magic + 1 : (unsigned)(magic + 1);
    *extra = d - residue > (1U << k);
    if (*extra) magic = magic * 2 + (2ULL * residue >= d);
    return wide ? magic + 1 : (unsigned)(magic + 1);
}

static int quotient(BackendState *s, int src, unsigned d, unsigned k, int wide, int uns) {
    if (!uns) {
        /* Signed inputs need one less bit of precision. Halve an even
           multiplier, or add back x for the signed high bit. The rounded
           reciprocal rounds negative exact multiples down as well. */
        unsigned long long magic = reciprocal(d, k, wide, 0);
        int high = (magic & 1) != 0;
        if (!high) {
            magic >>= 1;
            --k;
        }
        if (arm_constant(s, 9, magic) ||
            arm_regs(s, wide ? A64_SMULH : A64_SMULL, 1, 9, src, 9, 0) ||
            (high && arm_regs(s, A64_ADD, 1, 9, 9, src, wide ? 0 : 32)) ||
            ((!wide || k) && arm_immediate(s, A64_ASR, 1, 9, 9, wide ? k : 32 + k)) ||
            arm_immediate(s, A64_LSR, wide, 10, src, wide ? 63 : 31)) return -1;
        return arm_regs(s, A64_ADD, wide, 9, 9, 10, 0);
    }
    if (!wide && k == 31) {
        if (arm_constant(s, 9, d) || arm_regs(s, A64_CMP, 0, src, 9, 0, 0)) return -1;
        return arm_regs(s, A64_CSET, 0, 9, 0, 0, A64_HS);
    }
    int extra;
    unsigned long long magic = reciprocal(d, k, wide, &extra);
    if (arm_constant(s, 9, magic)) return -1;
    if (wide) {
        if (arm_regs(s, A64_UMULH, 1, 9, src, 9, 0)) return -1;
    } else {
        if (arm_regs(s, A64_UMULL, 1, 9, src, 9, 0)) return -1;
        if (!extra) return arm_immediate(s, A64_LSR, 1, 9, 9, 32 + k);
        if (arm_immediate(s, A64_LSR, 1, 9, 9, 32)) return -1;
    }
    if (extra && (arm_regs(s, A64_SUB, wide, 10, src, 9, 0) ||
                  arm_immediate(s, A64_LSR, wide, 10, 10, 1) ||
                  arm_regs(s, A64_ADD, wide, 9, 9, 10, 0))) return -1;
    return arm_immediate(s, A64_LSR, wide, 9, 9, k);
}

static int finish_integer(BackendState *s, const ArmValue *v) {
    return v->type == IR_INT && !v->low_word ? copy_reg(s, v->reg, v->reg, -4) : 0;
}

static int divide(BackendState *s, const ArmValue *v) {
    int wide = v->type >= IR_LONG;
    int uns = v->type == IR_UINT || v->type == IR_ULONG;
    int x = v->lhs->reg;
    int divisor = v->rhs->reg;
    int out = v->reg;
    int remainder = v->op[0] == '%';
    if (divisor == ARM_NO_REG) {
        unsigned d = v->rhs->literal, k = 0;
        if (d == 1) {
            if (remainder) return arm_constant(s, out, 0);
            return copy_reg(s, out, x, wide ? 0 : uns ? 4 : -4);
        }
        while ((d >> k) > 1U) ++k;
        if (!(d & (d - 1))) {
            if (uns && remainder) return arm_immediate(s, A64_AND, wide, out, x, d - 1);
            if (uns) return arm_immediate(s, A64_LSR, wide, out, x, k);
            /* Bias negative dividends so ASR rounds toward zero. */
            unsigned bits = wide ? 64 : 32;
            if (arm_immediate(s, A64_ASR, wide, 9, x, bits - 1) ||
                arm_immediate(s, A64_LSR, wide, 9, 9, bits - k) ||
                arm_regs(s, A64_ADD, wide, 9, x, 9, 0) ||
                arm_immediate(s, A64_ASR, wide, 9, 9, k)) return -1;
        } else {
            if (quotient(s, x, d, k, wide, uns)) return -1;
        }
        if (remainder && arm_constant(s, 10, d)) return -1;
        divisor = 10;
    } else if (arm_regs(s, uns ? A64_UDIV : A64_SDIV, wide, 9, x, divisor, 0)) return -1;
    if (remainder) {
        if (arm_regs(s, A64_MSUB, wide, out, 9, divisor, x)) return -1;
    } else if (copy_reg(s, out, 9, wide ? 0 : 4)) return -1;
    return finish_integer(s, v);
}

static int indexed(BackendState *s, int access, int store, int value, int base, const ArmValue *index) {
    int bytes = access < 0 ? -access : access;
    return arm_memory(s, store, access, value, base, index->reg, index->literal * (unsigned)bytes);
}

static int branch_zero(BackendState *s, int reg, int wide, int nonzero, const char *label) {
    arm_forget_values(s);
    if (s->backend->arm_word)
        return branch_word(s, (wide ? 0x80000000U : 0) | (nonzero ? 0x35000000U : 0x34000000U) |
                           (unsigned)reg, ARM_FIX_BRANCH19, label);
    char op[96];
    rt_copy_string(op, sizeof(op), nonzero ? "cbnz " : "cbz ");
    append_reg(op, reg, wide);
    append(op, ",");
    return emit_jump_to_label(s, op, label);
}

static int lower(BackendState *s, const ArmValue *v, const char *branch, ArmUse use) {
    if (!v->rhs) {
        if (v->op[0] == '#') return arm_constant(s, v->reg, v->literal);
        if (v->lhs) {
            if (lower(s, v->lhs, 0, ARM_VALUE)) return -1;
            int src = v->lhs->reg;
            if (v->op[0] == 'C') {
                int width = v->cast_width;
                if (v->low_word && (width == 4 || width == -4)) width = 0;
                return copy_reg(s, v->reg, src, width);
            }
            if (v->op[0] == '!') {
                if (arm_immediate(s, A64_CMP, v->lhs->type >= IR_LONG, src, 0, 0)) return -1;
                return arm_regs(s, A64_CSET, 0, v->reg, 0, 0, A64_EQ);
            }
            if (arm_regs(s, v->op[0] == '~' ? A64_MVN : A64_NEG, v->type >= IR_LONG, v->reg, src, 0, 0)) return -1;
            return finish_integer(s, v);
        }
        if (v->frame) {
            return arm_local_access(s, 0, type_access_size(v->frame->type_text, 1), v->reg, v->frame);
        }
        return 0;
    }
    if (v->load) {
        if (v->rhs->reg != ARM_NO_REG && lower(s, v->rhs, 0, ARM_VALUE)) return -1;
        return indexed(s, v->load, 0, v->reg, v->base, v->rhs);
    }
    if (v->op[0] == '*' && (v->rhs->op[0] == '#' || v->lhs->op[0] == '#')) {
        const ArmValue *x = v->rhs->op[0] == '#' ? v->lhs : v->rhs;
        unsigned factor = x == v->lhs ? v->rhs->literal : v->lhs->literal;
        int wide = v->type >= IR_LONG;
        unsigned shift = 0;
        while ((factor >> shift) > 1) ++shift;
        if (factor <= 1 || factor == (1U << shift) || factor == (1U << shift) + 1U) {
            if (lower(s, x, 0, ARM_VALUE)) return -1;
            if (!factor) return arm_constant(s, v->reg, 0);
            if (factor == (1U << shift)) {
                if (arm_immediate(s, A64_LSL, wide, v->reg, x->reg, shift)) return -1;
            } else if (arm_regs(s, A64_ADD, wide, v->reg, x->reg, x->reg, shift)) return -1;
            return finish_integer(s, v);
        }
    }
    if (v->op[0] == '+' && !v->lhs->rhs && comparison(v->rhs)) {
        const ArmValue *test = v->rhs;
        if (lower(s, v->lhs, 0, ARM_VALUE) || lower(s, test, 0, ARM_INCREMENT)) return -1;
        IrIntegerType type = test->lhs->type > test->rhs->type ? test->lhs->type : test->rhs->type;
        if (arm_regs(s, A64_CINC, v->type >= IR_LONG, v->reg, v->lhs->reg, 0,
                     condition(test->op, type == IR_UINT || type == IR_ULONG, 0))) return -1;
        return finish_integer(s, v);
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
            if (shifted) return finish_integer(s, v);
        }
        if (factor->op[0] == '#' && lower(s, factor, 0, ARM_VALUE)) return -1;
        if (arm_regs(s, A64_MADD, wide, v->reg, mul->lhs->reg, mul->rhs->reg, v->rhs->reg)) return -1;
        return finish_integer(s, v);
    }
    int rhs_reg = v->rhs->reg != ARM_NO_REG;
    if (lower(s, v->lhs, 0, ARM_VALUE) || (rhs_reg && !v->reuse_rhs && lower(s, v->rhs, 0, ARM_VALUE))) return -1;
    if (v->op[0] == '/' || v->op[0] == '%') return divide(s, v);
    if (precedence(v->op) == 6) {
        ArmOp shift = v->op[0] == '<' ? A64_LSL : v->type == IR_UINT || v->type == IR_ULONG ? A64_LSR : A64_ASR;
        if (rhs_reg) {
            if (arm_regs(s, shift, v->type >= IR_LONG, v->reg, v->lhs->reg, v->rhs->reg, 0)) return -1;
        } else if (arm_immediate(s, shift, v->type >= IR_LONG, v->reg, v->lhs->reg, v->rhs->literal)) return -1;
        return finish_integer(s, v);
    }
    IrIntegerType common = v->lhs->type > v->rhs->type ? v->lhs->type : v->rhs->type;
    int wide = common >= IR_LONG;
    int cmp = comparison(v);
    char op = v->op[0];
    if (branch && cmp && (op == '=' || op == '!') && !rhs_reg && !v->rhs->literal) {
        return branch_zero(s, v->lhs->reg, wide, (op == '!') == (use == ARM_BACKEDGE), branch);
    }
    if (cmp) {
        if (rhs_reg ? arm_regs(s, A64_CMP, wide, v->lhs->reg, v->rhs->reg, 0, 0) :
            arm_immediate(s, A64_CMP, wide, v->lhs->reg, 0, v->rhs->literal)) return -1;
        if (use == ARM_INCREMENT) return 0;
        ArmCondition cond = condition(v->op, common == IR_UINT || common == IR_ULONG, branch && use != ARM_BACKEDGE);
        if (branch) return arm_branch(s, cond, branch);
        return arm_regs(s, A64_CSET, 0, v->reg, 0, 0, cond);
    }
    ArmOp code = op == '+' ? A64_ADD : op == '-' ? A64_SUB : op == '*' ? A64_MUL :
                 op == '&' ? A64_AND : op == '^' ? A64_EOR : A64_ORR;
    if (rhs_reg ? arm_regs(s, code, wide, v->reg, v->lhs->reg, v->rhs->reg, 0) :
        arm_immediate(s, code, wide, v->reg, v->lhs->reg, v->rhs->literal)) return -1;
    return finish_integer(s, v);
}

typedef struct {
    ArmValue *value;
    const BackendLocal *local;
    const ExprToken *literal;
    int address;
    int reg;
} ArmArgument;

static int argument_conversion(BackendState *s, char code, int dst, const ArmValue *v) {
    int src = v->reg;
    if (code == 'b') {
        if (arm_immediate(s, A64_CMP, v->type >= IR_LONG, src, 0, 0)) return -1;
        return arm_regs(s, A64_CSET, 0, dst, 0, 0, A64_NE);
    }
    if (code == 'c' || code == 'C' || code == 's' || code == 'S') {
        ArmOp op = code == 'c' ? A64_SXTB : code == 'C' ? A64_UXTB : code == 's' ? A64_SXTH : A64_UXTH;
        return arm_regs(s, op, code == 'c' || code == 's', dst, src, 0, 0);
    }
    int width = code == 'i' && v->type != IR_INT ? -4 : code == 'I' && v->type != IR_UINT ? 4 : 0;
    return copy_reg(s, dst, src, width);
}

/* Preflight the entire argument list before emitting anything. Previously
   assigned argument registers are below the scratch-register watermark. */
int arm_direct_arguments(ExprParser *parser, const char *signature) {
    BackendState *s = parser->state;
    ArmPlan plan;
    plan.parser = *parser;
    plan.count = 0;
    ExprParser *p = &plan.parser;
    ArmArgument args[16] = {0};
    int count = 0, gp = 0, fp = 0;
    for (;;) {
        char code = signature[count];
        if (!code || count == 16 || code == '.' || code == 'a' || code == 'V' || code == 'q' || code == 'Q') return 0;
        ArmArgument *arg = &args[count++];
        arg->reg = code == 'd' ? fp++ : gp++;
        if (arg->reg >= 8) return 0;
        if (code == 'p' && p->current.kind == EXPR_TOKEN_STRING) {
            arg->literal = &p->operand->token;
            expr_next(p);
        } else if (code == 'd' || (code == 'p' && p->current.kind != EXPR_TOKEN_NUMBER)) {
            arg->address = code == 'p' && expr_match_punct(p, "&");
            if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
            int i = find_local(s, p->current.text);
            if (i < 0) return 0;
            const BackendLocal *local = &s->locals[i];
            if (local->static_storage || local->indirect_object || compiler_ir_mentions_volatile(s->ir, local->name))
                return 0;
            if (code == 'd') {
                if (!names_equal(local->type_text, "double")) return 0;
            } else if (arg->address || local->is_array) {
                if (local->cached_register >= 0) return 0;
                arg->address = 1;
            } else if (!local->pointer_depth) return 0;
            arg->local = local;
            expr_next(p);
        } else {
            plan.temps = arg->reg;
            arg->value = parse(&plan, 1, 0);
            if (!arg->value || !assign_regs(&plan, arg->value, arg->reg)) return 0;
        }
        if (!expr_match_punct(p, ",")) break;
    }
    if (p->current.kind != EXPR_TOKEN_PUNCT || !names_equal(p->current.text, ")") || signature[count]) return 0;
    for (int i = 0; i < count; ++i) {
        ArmArgument *arg = &args[i];
        int dst = arg->reg;
        if (arg->value) {
            if (lower(s, arg->value, 0, ARM_VALUE) ||
                argument_conversion(s, signature[i], dst, arg->value)) return -1;
        } else if (arg->literal) {
            if (arm_load_literal(s, dst, arg->literal->text, arg->literal->text_length)) return -1;
        } else if (signature[i] == 'd') {
            if (arm_frame_access(s, 0, 8, 9, arg->local->offset) ||
                arm_float(s, A64_TO_DOUBLE, dst, 9, 0)) return -1;
        } else if (arg->address) {
            if (emit_local_address(s, arg->local->offset, xregs[dst])) return -1;
        } else if (emit_load_name_into_register(s, arg->local->name, xregs[dst])) return -1;
    }
    *parser = *p;
    return 1;
}

static int store_cursor(ArmPlan *plan) {
    ExprParser probe = plan->parser;
    int base, offset;
    ArmAddressMode mode;
    int access = cursor_operand(&probe, &base, &offset, &mode);
    if (!access || !expr_match_punct(&probe, "=")) return 0;
    ExprParser rhs = probe;
    int src, step;
    ArmAddressMode read_mode;
    if (expr_match_punct(&rhs, "*")) {
        int load = cursor_operand(&rhs, &src, &step, &read_mode);
        if (load && src != base && rhs.current.kind == EXPR_TOKEN_EOF) {
            if (cursor_memory(rhs.state, 0, load, 0, src, step, read_mode) ||
                cursor_memory(rhs.state, 1, access, 0, base, offset, mode)) return -1;
            return 1;
        }
    }
    plan->parser = probe;
    ArmValue *value = parse(plan, 1, 0);
    if (!value || plan->parser.current.kind != EXPR_TOKEN_EOF || !assign_regs(plan, value, 0) ||
        value->reg == base) return 0;
    if (lower(probe.state, value, 0, ARM_VALUE) ||
        cursor_memory(probe.state, 1, access, value->reg, base, offset, mode)) return -1;
    return 1;
}

static int store_indexed(ArmPlan *plan, ArmValue *address) {
    ExprParser *p = &plan->parser;
    BackendState *s = p->state;
    if (!address || !address->load || !expr_match_punct(p, "=")) return 0;
    ArmValue *index = address->rhs;
    ArmValue *value = parse(plan, 1, 0);
    if (!value || p->current.kind != EXPR_TOKEN_EOF ||
        (!immediate_index(index) && !assign_regs(plan, index, ARM_NO_REG)) || !assign_regs(plan, value, ARM_NO_REG)) return 0;
    if (index->reg != ARM_NO_REG && lower(s, index, 0, ARM_VALUE)) return -1;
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
        IrRange range = {ir->instructions[first+n].operands, 0};
        expr_begin_range(p, s, range);
        dst[n] = take_local(p);
        if (!dst[n] || !names_equal(dst[n]->type_text, "unsigned int") || !expr_match_punct(p, "+=")) break;
        load[n] = parse(&plan, 1, 0);
        if (!load[n] || !load[n]->load || p->current.kind != EXPR_TOKEN_EOF ||
            !assign_regs(&plan, load[n], ARM_NO_REG)) break;
    }
    if (n < 2) return 0;
    for (int k = 0; k < n; ++k)
        if (lower(s, load[k], 0, ARM_VALUE)) return -1;
    for (int k = 0; k < n; ++k) {
        int reg = cached_number(s, dst[k]->cached_register);
        if (arm_regs(s, A64_ADD, 0, reg, reg, load[k]->reg, 0)) return -1;
    }
    return n;
}

typedef struct {
    const BackendLocal *index;
    const BackendLocal *bound;
    const BackendLocal *dst;
    int base;
    int bytes;
    int store;
    int wide_sum;
    int invert;
    int reverse;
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

static int unit_stride(BackendState *s, size_t first, size_t latch, VectorLoop *loop) {
    const CompilerIr *ir = s->ir;
    if (latch < first + 2 || !starts_with(ir->lines[latch-1], "eval ")) return 0;
    ExprParser parser;
    ExprParser *p = &parser;
    IrRange range = {ir->instructions[first-1].operands, 0};
    expr_begin_range(p, s, range);
    loop->index = take_local(p);
    if (!loop->index || !expr_match_punct(p, "<")) return 0;
    loop->bound = take_local(p);
    if (!loop->bound || p->current.kind != EXPR_TOKEN_EOF || loop->index == loop->bound ||
        !names_equal(loop->index->type_text, loop->bound->type_text) ||
        (!names_equal(loop->index->type_text, "unsigned int") &&
         !names_equal(loop->index->type_text, "unsigned long"))) return 0;
    range.first = ir->instructions[latch-1].operands;
    expr_begin_range(p, s, range);
    return incremented(p) == loop->index;
}

static int scan_test(ExprParser *p, const BackendLocal *index, int *base, int *value) {
    const BackendLocal *src = take_local(p);
    if (!src || !names_equal(src->type_text, "unsigned char*") ||
        !expr_match_punct(p, "[") || take_local(p) != index || !expr_match_punct(p, "]") ||
        !expr_match_punct(p, "==")) return 0;
    *base = cached_number(p->state, src->cached_register);
    if ((p->current.kind == EXPR_TOKEN_NUMBER || p->current.kind == EXPR_TOKEN_CHAR) &&
        !p->current.number_is_floating && (unsigned long long)p->current.number_value <= 255U) {
        *value = -(int)p->current.number_value - 1;
        expr_next(p);
        return 1;
    }
    const BackendLocal *byte = take_local(p);
    if (!byte || !names_equal(byte->type_text, "unsigned char")) return 0;
    *value = cached_number(p->state, byte->cached_register);
    return 1;
}

static int loop_label(BackendState *s, const char *label) {
    char scoped[128];
    write_label_name(s, scoped, sizeof(scoped), label);
    append(scoped, ":");
    return emit_line(s, scoped);
}

/* Skip only full, page-contained groups. Re-enter the scalar test on a
   match so the original return expression is evaluated exactly once. */
int arm_scan_loop(BackendState *s, size_t first, size_t latch, const char *test) {
    VectorLoop loop = {0};
    const IrInstruction *op = &s->ir->instructions[first];
    if (!unit_stride(s, first, latch, &loop) || compiler_ir_mentions_volatile(s->ir, op->line)) return 0;
    ExprParser p;
    IrRange range = {op->operands, 0};
    expr_begin_range(&p, s, range);
    int base, other, a, b;
    if (!scan_test(&p, loop.index, &base, &a)) return 0;
    int pair = expr_match_punct(&p, "||");
    if (pair && (!scan_test(&p, loop.index, &other, &b) || other != base)) return 0;
    if (p.current.kind != EXPR_TOKEN_EOF) return 0;
    int i = cached_number(s, loop.index->cached_register);
    int n = cached_number(s, loop.bound->cached_register);
    int wide = names_equal(loop.index->type_text, "unsigned long");
    char label[64] = "scan_";
    rt_unsigned_to_string(first, label + 5, sizeof(label) - 5);
    if (arm_regs(s, A64_CMP, wide, i, n, 0, 0) || arm_branch(s, A64_HS, test) ||
        arm_regs(s, A64_SUB, wide, 2, n, i, 0) ||
        arm_immediate(s, A64_LSR, wide, 2, 2, 4) || branch_zero(s, 2, wide, 0, test) ||
        arm_regs(s, A64_ADD, 1, 1, base, i, 0)) return -1;
    for (int k = 0; k <= pair; ++k) {
        int reg = k ? b : a;
        if (reg < 0) {
            if (arm_constant(s, 3, -reg - 1)) return -1;
            reg = 3;
        }
        if (arm_vector(s, V_DUP_B, 2+k, reg, 0)) return -1;
    }
    if (loop_label(s, label) || arm_immediate(s, A64_AND, 1, 3, 1, 4095) ||
        arm_immediate(s, A64_CMP, 1, 3, 0, 4080) || arm_branch(s, A64_HI, test) ||
        arm_vector(s, V_LDR, 0, 1, 0) ||
        (pair && arm_vector(s, V_CMEQ_B, 1, 0, 3)) ||
        arm_vector(s, V_CMEQ_B, 0, 0, 2) || (pair && arm_vector(s, V_ORR, 0, 0, 1)) ||
        arm_first_hit(s, 0) || arm_regs(s, A64_ADD, wide, i, i, 0, 0) ||
        arm_immediate(s, A64_CMP, 1, 0, 0, 16) || arm_branch(s, A64_NE, test) ||
        arm_immediate(s, A64_ADD, 1, 1, 1, 16) || arm_immediate(s, A64_SUB, wide, 2, 2, 1) ||
        branch_zero(s, 2, wide, 1, label)) return -1;
    return 1;
}

/* Recognize a single unit-stride operation. The original scalar loop is
   retained for short inputs, residual elements and unsafe overlap. */
static int vector_plan(BackendState *s, size_t first, size_t latch, VectorLoop *loop) {
    if (!unit_stride(s, first, latch, loop)) return 0;
    const CompilerIr *ir = s->ir;
    ArmPlan plan;
    plan.count = 0;
    ExprParser *p = &plan.parser;
    IrRange range = {0};
    size_t end = latch - 1;
    if (end > first + 1 && names_equal(ir->lines[first], "scope-enter") &&
        names_equal(ir->lines[end-1], "scope-exit")) {
        ++first;
        --end;
    }
    const char *body = ir->lines[first];
    if (compiler_ir_mentions_volatile(ir, body)) return 0;
    const IrInstruction *stmt = &ir->instructions[first];
    int conditional = stmt->op == IR_BRANCH;
    if (conditional) {
        if (end != first + 3 || stmt[1].op != IR_EVAL || stmt[2].op != IR_LABEL ||
            !names_equal(stmt->name, stmt[2].name)) return 0;
        range.first = stmt[1].operands;
        expr_begin_range(p, s, range);
        loop->dst = incremented(p);
    } else if (end != first + 1 || stmt->op != IR_EVAL) return 0;
    range.first = stmt->operands;
    expr_begin_range(p, s, range);
    if (!conditional) {
        loop->dst = take_local(p);
        if (expr_match_punct(p, "[")) {
            if (take_local(p) != loop->index || !expr_match_punct(p, "]") || !expr_match_punct(p, "=")) return 0;
            loop->store = 1;
        } else if (!expr_match_punct(p, "+=")) return 0;
    }
    if (!loop->dst || loop->dst == loop->index || loop->dst == loop->bound) return 0;
    loop->wide_sum = names_equal(loop->dst->type_text, "unsigned long");
    if (!loop->store && !loop->wide_sum && !names_equal(loop->dst->type_text, "unsigned int")) return 0;
    ArmValue *value = parse(&plan, 1, 0);
    if (!value || p->current.kind != EXPR_TOKEN_EOF) return 0;
    if (!conditional && !loop->store && value->op[0] == '^') {
        ArmValue *prev = value->rhs;
        value = value->lhs;
        int i = cached_number(s, loop->index->cached_register);
        if (prev->load != 4 || value->load != 4 || value->base != prev->base ||
            prev->rhs->op[0] != '-' || prev->rhs->lhs->reg != i ||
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
        } else {
            if (!comparison(value)) return 0;
            loop->reverse = names_equal(value->op, "<") || names_equal(value->op, ">=");
            loop->invert = names_equal(value->op, "!=") || names_equal(value->op, "<=") || names_equal(value->op, ">=");
        }
        loop->op = value->op[0];
        if (comparison(value)) loop->op = precedence(value->op) == 4 ? '=' : '>';
        loop->constant = value->rhs->literal;
        value = value->lhs;
    } else if (conditional) return 0;
    if (value->load != 4 && (value->load != 1 || loop->constant > 255)) return 0;
    if (loop->store && !names_equal(loop->dst->type_text, value->load == 1 ? "unsigned char*" : "unsigned int*")) return 0;
    if (value->rhs->reg != cached_number(s, loop->index->cached_register)) return 0;
    loop->base = value->base;
    loop->bytes = value->load;
    return 1;
}

/* The loop planner uses a small, fixed subset of NEON arrangements. */
const ArmVectorForm arm_vector_forms[] = {
    {"add", ".4s", ".4s", 0x4ea08400U}, {"sub", ".4s", ".4s", 0x6ea08400U},
    {"eor", ".16b", ".16b", 0x6e201c00U}, {"cmeq", ".4s", ".4s", 0x6ea08c00U},
    {"cmeq", ".16b", ".16b", 0x6e208c00U}, {"cmhi", ".4s", ".4s", 0x6ea03400U},
    {"cmhi", ".16b", ".16b", 0x6e203400U}, {"umull", ".2d", ".2s", 0x2ea0c000U},
    {"umull2", ".2d", ".4s", 0x6ea0c000U}, {"uzp2", ".4s", ".4s", 0x4e805800U},
    {"mls", ".4s", ".4s", 0x6ea09400U}, {"ushr", ".4s", ".4s", 0x6f000400U},
    {"ushr", ".16b", ".16b", 0x6f000400U}, {"uaddlp", ".8h", ".16b", 0x6e202800U},
    {"uadalp", ".4s", ".8h", 0x6e606800U}, {"addv", "s", ".4s", 0x4eb1b800U},
    {"fmov", "w", "s", 0x1e260000U}, {"movi", ".4s", "", 0x4f000400U},
    {"dup", ".4s", "w", 0x4e040c00U}, {"dup", ".16b", "w", 0x4e010c00U},
    {"ldr", "q", "x", 0x3dc00000U}, {"str", "q", "x", 0x3d800000U},
    {"and", ".16b", ".16b", 0x4e201c00U}, {"orr", ".16b", ".16b", 0x4ea01c00U},
    {"bic", ".16b", ".16b", 0x4e601c00U}, {"cmhs", ".16b", ".16b", 0x6e203c00U},
    {"cmtst", ".16b", ".16b", 0x4e208c00U}, {"ushl", ".16b", ".16b", 0x6e204400U},
    {"add", ".16b", ".16b", 0x4e208400U}, {"sub", ".16b", ".16b", 0x6e208400U},
    {"add", ".2d", ".2d", 0x4ee08400U}, {"mvn", ".16b", ".16b", 0x6e205800U},
    {"dup", ".8h", "w", 0x4e020c00U}, {"uadalp", ".8h", ".16b", 0x6e206800U},
    {"uadalp", ".2d", ".4s", 0x6ea06800U}, {"uaddlv", "s", ".8h", 0x6e703800U},
    {"umaxv", "b", ".16b", 0x6e30a800U}, {"addp", "d", ".2d", 0x5ef1b800U},
    {"shrn", ".8b", ".8h", 0x0f008400U}, {"sli", ".16b", ".16b", 0x6f085400U},
    {"ext", ".16b", ".16b", 0x6e000000U}, {"umov", "w", ".b", 0x0e013c00U},
    {"ld3", ".16b", "x", 0x4c404000U}, {"ld4", ".16b", "x", 0x4c400000U},
    {"st3", ".16b", "x", 0x4c004000U}, {"st4", ".16b", "x", 0x4c000000U},
    {"tbl", ".16b", ".16b", 0x4e002000U}, {"tbl", ".16b", ".16b", 0x4e006000U},
    {"tbx", ".16b", ".16b", 0x4e007000U},
    {"rbit", "x", "x", 0xdac00000U}, {"clz", "x", "x", 0xdac01000U},
    {"uaddlp", ".4s", ".8h", 0x6e602800U},
    {"ldur", "q", "x", 0x3cc00000U}, {"stur", "q", "x", 0x3c800000U},
    {"clz", "w", "w", 0x5ac01000U}, {"rev", "x", "x", 0xdac00c00U}
};

unsigned arm_encode_vector(ArmVectorOp op, unsigned d, unsigned n, unsigned operand) {
    unsigned bits = arm_vector_forms[op].bits | n << 5 | d;
    if (op <= V_MLS || (op >= V_AND && op <= V_ADD_D) || op == V_SLI ||
        (op >= V_TBL2 && op <= V_TBX4)) return bits | operand << 16;
    if (op == V_LANE) return bits | operand << 17;
    if (op == V_SHRN) return bits | (16U - operand) << 16;
    if (op == V_EXT) return bits | (operand & 31) << 16 | (operand >> 5) << 11;
    if (op == V_USHR || op == V_USHR_B) return bits | ((op == V_USHR ? 64U : 16U) - operand) << 16;
    if (op == V_LDR || op == V_STR) return bits | (operand / 16) << 10;
    if (op == V_LDUR || op == V_STUR) return bits | (operand & 511U) << 12;
    return bits;
}

static void vector_reg_name(char *line, const char *shape, unsigned reg) {
    append(line, *shape == '.' ? "v" : shape);
    append_number(line, reg);
    if (*shape == '.') append(line, shape);
}

static void vector_list(char *line, unsigned first, unsigned count) {
    append(line, "{");
    vector_reg_name(line, ".16b", first);
    append(line, "-");
    vector_reg_name(line, ".16b", first + count - 1);
    append(line, "}");
}

int arm_vector(BackendState *s, ArmVectorOp op, unsigned d, unsigned n, unsigned operand) {
    arm_forget_values(s);
    if (s->backend->arm_word) return machine(s, arm_encode_vector(op, d, n, operand));
    char line[96];
    const ArmVectorForm *form = &arm_vector_forms[op];
    rt_copy_string(line, sizeof(line), form->name);
    append(line, " ");
    int multi = op >= V_LD3 && op <= V_ST4;
    int table = op >= V_TBL2 && op <= V_TBX4;
    if (multi) vector_list(line, d, op == V_LD3 || op == V_ST3 ? 3 : 4);
    else vector_reg_name(line, form->dst, d);
    append(line, ", ");
    int unscaled = op == V_LDUR || op == V_STUR;
    int memory = op == V_LDR || op == V_STR || multi || unscaled;
    if (memory) append(line, "[");
    if (op == V_MOVI) append(line, "#0");
    else if (table) vector_list(line, n, op == V_TBL2 ? 2 : 4);
    else if (memory && n == ARM_SP) append(line, "sp");
    else vector_reg_name(line, form->src, n);
    if (op <= V_MLS || (op >= V_AND && op <= V_ADD_D) || table || op == V_EXT) {
        append(line, ", ");
        vector_reg_name(line, form->src, operand & 31);
        if (op == V_EXT) {
            append(line, ", #");
            append_number(line, operand >> 5);
        }
    } else if (op == V_LANE) {
        append(line, "[");
        append_number(line, operand);
        append(line, "]");
    } else if (unscaled) {
        append(line, (int)operand < 0 ? ", #-" : ", #");
        append_number(line, (int)operand < 0 ? 0U - operand : operand);
    } else if (operand || op == V_SLI) {
        append(line, ", #");
        append_number(line, operand);
    }
    if (memory) append(line, "]");
    return emit_instruction(s, line);
}

static int vector_remainder(BackendState *s, unsigned shift) {
    for (int i = 0; i < 2; ++i) {
        if (arm_vector(s, V_UMULL, 6, i, 2) || arm_vector(s, V_UMULL2, 7, i, 2) ||
            arm_vector(s, V_UZP2, 6, 6, 7) || arm_vector(s, V_USHR, 6, 6, shift) ||
            arm_vector(s, V_MLS, i, 6, 3)) return -1;
    }
    return 0;
}

/* For pure sums the scalar loop can consume the remaining trip count
   directly. Restore the induction variable even when it is live on exit. */
static int sum_tail(BackendState *s, const VectorLoop *loop, const char *test, const char *exit) {
    int wide = names_equal(loop->index->type_text, "unsigned long");
    int index = cached_number(s, loop->index->cached_register);
    int bound = cached_number(s, loop->bound->cached_register);
    int dst = cached_number(s, loop->dst->cached_register);
    int bytes = loop->bytes;
    if (loop_label(s, test) || arm_regs(s, A64_CMP, wide, index, bound, 0, 0) ||
        arm_branch(s, A64_HS, exit) || arm_regs(s, A64_SUB, wide, 2, bound, index, 0) ||
        arm_regs(s, A64_ADD, 1, 0, loop->base, index, bytes == 1 ? 0 : 2) ||
        copy_reg(s, index, bound, wide ? 0 : 4) || emit_line(s, "4:") ||
        cursor_memory(s, 0, bytes, 1, 0, bytes, A64_POST_INDEX) ||
        arm_regs(s, A64_ADD, loop->wide_sum, dst, dst, 1, 0) ||
        arm_immediate(s, A64_SUB, 1, 2, 2, 1) ||
        arm_local_branch(s, 0xb5000002U, ARM_FIX_BRANCH19, "4b", "cbnz x2, 4b")) return -1;
    return 1;
}

int arm_vector_loop(BackendState *s, size_t first, size_t latch, const char *test) {
    VectorLoop loop = {0};
    if (!vector_plan(s, first, latch, &loop)) return 0;
    int sum = !loop.store && !loop.op;
    const char *exit = s->ir->instructions[first-1].name;
    if (s->ir->disabled_optimizations & COMPILER_DISABLE_VECTORIZE)
        return sum ? sum_tail(s, &loop, test, exit) : 0;
    int index = cached_number(s, loop.index->cached_register);
    int bound = cached_number(s, loop.bound->cached_register);
    int dst = cached_number(s, loop.dst->cached_register);
    int wide = names_equal(loop.index->type_text, "unsigned long");
    int bytes = loop.bytes == 1;
    unsigned shift = (bytes ? 5 : 3) + sum;
    char label[64] = "vector_";
    rt_unsigned_to_string(first, label + 7, sizeof(label) - 7);
    if (arm_regs(s, A64_CMP, wide, index, bound, 0, 0) || arm_branch(s, A64_HS, test) ||
        arm_regs(s, A64_SUB, wide, 2, bound, index, 0) ||
        arm_immediate(s, A64_LSR, wide, 2, 2, shift) ||
        branch_zero(s, 2, wide, 0, test) ||
        arm_regs(s, A64_ADD, 1, 0, loop.base, index, bytes ? 0 : 2)) return -1;
    if (loop.store) {
        /* A forward store less than one batch ahead can change a later
           input within that batch. Falling back also covers in-place use. */
        if (arm_regs(s, A64_SUB, 1, 3, dst, loop.base, 0) ||
            arm_immediate(s, A64_CMP, 1, 3, 0, 32) || arm_branch(s, A64_LO, test) ||
            arm_regs(s, A64_ADD, 1, 1, dst, index, bytes ? 0 : 2)) return -1;
    } else if (arm_vector(s, V_MOVI, 4, 0, 0) || arm_vector(s, V_MOVI, 5, 0, 0)) return -1;
    if (sum && (arm_vector(s, V_MOVI, 6, 0, 0) || arm_vector(s, V_MOVI, 7, 0, 0))) return -1;
    int adjacent = !loop.store && loop.op == '^';
    if (adjacent) {
        if (branch_zero(s, index, wide, 0, test) || arm_immediate(s, A64_SUB, 1, 1, 0, 4)) return -1;
    } else if (loop.op == '%') {
        if (arm_constant(s, 3, loop.magic) || arm_vector(s, V_DUP, 2, 3, 0) ||
            arm_constant(s, 3, loop.constant) || arm_vector(s, V_DUP, 3, 3, 0)) return -1;
    } else if (loop.op && (arm_constant(s, 3, loop.constant) ||
                           arm_vector(s, bytes ? V_DUP_B : V_DUP, 2, 3, 0))) return -1;
    if (arm_regs(s, A64_ADD, wide, index, index, 2, shift)) return -1;
    if (loop_label(s, label) || pair_transfer(s, 0, 0, 1, 0, 32, A64_POST_INDEX, 1) ||
        (sum && pair_transfer(s, 0, 2, 3, 0, 32, A64_POST_INDEX, 1))) return -1;
    if (adjacent) {
        if (pair_transfer(s, 0, 2, 3, 1, 32, A64_POST_INDEX, 1) ||
            arm_vector(s, V_EOR, 0, 0, 2) || arm_vector(s, V_EOR, 1, 1, 3)) return -1;
    } else if (loop.op == '%') {
        if (vector_remainder(s, loop.shift)) return -1;
    } else if (loop.op) {
        ArmVectorOp op = loop.op == '=' ? (bytes ? V_CMEQ_B : V_CMEQ) :
                         loop.op == '>' ? (bytes ? V_CMHI_B : V_CMHI) :
                         loop.op == '+' ? (bytes ? V_ADD_B : V_ADD) :
                         loop.op == '-' ? (bytes ? V_SUB_B : V_SUB) : V_EOR;
        for (int i = 0; i < 2; ++i)
            if (arm_vector(s, op, i, loop.reverse ? 2 : i, loop.reverse ? i : 2) ||
                (loop.invert && arm_vector(s, V_NOT, i, i, 0))) return -1;
    }
    if (loop.store) {
        if (pair_transfer(s, 1, 0, 1, 1, 32, A64_POST_INDEX, 1)) return -1;
    } else if (bytes || loop.wide_sum) {
        for (int i = 0; i < (sum ? 4 : 2); ++i) {
            if ((loop.op == '=' || loop.op == '>') &&
                arm_vector(s, bytes ? V_USHR_B : V_USHR, i, i, bytes ? 7 : 31)) return -1;
            if (bytes && arm_vector(s, V_UADDLP, i, i, 0)) return -1;
            if (bytes && loop.wide_sum && arm_vector(s, V_UADDLP_S, i, i, 0)) return -1;
            if (arm_vector(s, loop.wide_sum ? V_PADAL_D : V_UADALP, 4+i, i, 0)) return -1;
        }
    } else {
        ArmVectorOp op = loop.op == '=' || loop.op == '>' ? V_SUB : V_ADD;
        for (int i = 0; i < (sum ? 4 : 2); ++i)
            if (arm_vector(s, op, 4+i, 4+i, i)) return -1;
    }
    if (arm_immediate(s, A64_SUB, 1, 2, 2, 1) || branch_zero(s, 2, 1, 1, label)) return -1;
    if (sum) {
        ArmVectorOp add = loop.wide_sum ? V_ADD_D : V_ADD;
        if (arm_vector(s, add, 4, 4, 6) || arm_vector(s, add, 5, 5, 7)) return -1;
    }
    if (loop.wide_sum) {
        if (arm_vector(s, V_ADD_D, 4, 4, 5) || arm_vector(s, V_ADDP_D, 4, 4, 0) ||
            arm_float(s, A64_FROM_DOUBLE, 3, 4, 0) || arm_regs(s, A64_ADD, 1, dst, dst, 3, 0)) return -1;
    } else if (!loop.store && (arm_vector(s, V_ADD, 4, 4, 5) ||
        arm_vector(s, V_ADDV, 4, 4, 0) || arm_vector(s, V_FMOV, 3, 4, 0) ||
        arm_regs(s, A64_ADD, 0, dst, dst, 3, 0))) return -1;
    return sum ? sum_tail(s, &loop, test, exit) : 0;
}

static int pointer_offset(ArmPlan *plan, int out, int base, int step, ArmOp update) {
    ExprParser *p = &plan->parser;
    BackendState *s = p->state;
    ArmValue *amount = parse(plan, 8, 0);
    if (step <= 0 || !amount || p->current.kind != EXPR_TOKEN_EOF) return 0;
    if (amount->op[0] == '#' && amount->literal <= 4095U / (unsigned)step)
        return arm_immediate(s, update, 1, out, base, amount->literal * step) ? -1 : 1;
    if ((step & (step - 1)) || !assign_regs(plan, amount, 0)) return 0;
    unsigned shift = 0;
    while ((1U << shift) < (unsigned)step) ++shift;
    if (lower(s, amount, 0, ARM_VALUE)) return -1;
    return arm_regs(s, update, 1, out, base, amount->reg, shift) ? -1 : 1;
}

static int pointer_value(ArmPlan *plan, const BackendLocal *dst) {
    ExprParser *p = &plan->parser;
    BackendState *s = p->state;
    int out = dst ? cached_number(s, dst->cached_register) : 0;
    if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
    const BackendLocal *src = cached(s, p->current.text);
    if (!src || !src->pointer_depth) return 0;
    int base = cached_number(s, src->cached_register);
    expr_next(p);
    if (p->current.kind == EXPR_TOKEN_EOF) return copy_reg(s, out, base, 0) ? -1 : 1;
    int sub = expr_match_punct(p, "-");
    if (!sub && !expr_match_punct(p, "+")) return 0;
    return pointer_offset(plan, out, base, array_index_scale(s, src->type_text, 1), sub ? A64_SUB : A64_ADD);
}

static int cursor_assignment(ExprParser *p, const BackendLocal *dst, const char *op) {
    ExprParser probe = *p;
    if (!expr_match_punct(&probe, "*")) return 0;
    int base, offset;
    ArmAddressMode mode;
    int access = cursor_operand(&probe, &base, &offset, &mode);
    if (!access || probe.current.kind != EXPR_TOKEN_EOF) return 0;
    BackendState *s = p->state;
    int out = cached_number(s, dst->cached_register);
    if (out == base) return 0;
    int width = type_access_size(dst->type_text, 1);
    if (!*op) {
        if (cursor_memory(s, 0, access, out, base, offset, mode)) return -1;
    } else {
        ArmOp code = *op == '+' ? A64_ADD : *op == '-' ? A64_SUB : *op == '^' ? A64_EOR :
                     *op == '&' ? A64_AND : *op == '|' ? A64_ORR : A64_CMP;
        if (code == A64_CMP) return 0;
        if (cursor_memory(s, 0, access, 0, base, offset, mode) ||
            arm_regs(s, code, width == 0, out, out, 0, 0)) return -1;
    }
    return copy_reg(s, out, out, width) ? -1 : 1;
}

int arm_try_scalar(BackendState *s, IrRange expr, const char *target, const char *branch, ArmUse use) {
    int discard = use == ARM_DISCARD;
    ArmPlan plan;
    plan.count = 0;
    plan.temps = target || discard ? 0 : 1;
    ExprParser *p = &plan.parser;
    expr_begin_range(p, s, expr);
    const BackendLocal *dst = target ? destination(s, target) : 0;
    char op[3] = {0};
    int increment = 0;
    if (discard) {
        if (expr_match_punct(p, "*")) {
            ExprParser saved = *p;
            int handled = store_cursor(&plan);
            if (handled) return handled;
            *p = saved;
            plan.count = plan.temps = 0;
            return store_indexed(&plan, dereference(&plan, 0));
        }
        if (expr_is_incdec_text(p->current.text)) {
            increment = 1;
            op[0] = p->current.text[0];
            expr_next(p);
        }
        if (p->current.kind != EXPR_TOKEN_IDENTIFIER) return 0;
        dst = destination(s, p->current.text);
        if (dst && dst->pointer_depth && !increment && p->operand->next &&
            names_equal(p->operand->next->token.text, "[")) return store_indexed(&plan, parse(&plan, 9, 0));
        expr_next(p);
        if (!increment) {
            if (expr_is_incdec_text(p->current.text)) increment = 1;
            else if (!expr_is_assignment_operator_text(p->current.text)) return 0;
            if (increment) op[0] = p->current.text[0];
            else if (!names_equal(p->current.text, "="))
                rt_copy_string(op, sizeof(op), expr_binary_op_for_assignment(p->current.text));
            expr_next(p);
        }
        if (dst && dst->pointer_depth && (op[0] == '+' || op[0] == '-')) {
            int step = array_index_scale(s, dst->type_text, 1);
            int reg = cached_number(s, dst->cached_register);
            if (step <= 0) return 0;
            ArmOp update = op[0] == '+' ? A64_ADD : A64_SUB;
            if (increment) {
                if (p->current.kind != EXPR_TOKEN_EOF || step > 4095) return 0;
                return arm_immediate(s, update, 1, reg, reg, step) ? -1 : 1;
            }
            return pointer_offset(&plan, reg, reg, step, update);
        }
    }
    if (dst && dst->pointer_depth && !op[0] && use != ARM_INCREMENT)
        return pointer_value(&plan, dst);
    if (!target && !discard && !branch && use == ARM_VALUE &&
        text_contains(function_return_type(s, s->current_function), "*")) return pointer_value(&plan, 0);
    if ((discard || target) && (!dst || dst->pointer_depth)) return 0;
    if (dst && dst->cached_register >= 0 && !increment && use != ARM_INCREMENT) {
        int handled = cursor_assignment(p, dst, op);
        if (handled) return handled;
    }
    ArmValue *root = increment ? node(&plan) : parse(&plan, 1, 0);
    if (!root || p->current.kind != EXPR_TOKEN_EOF) return 0;
    if (increment) {
        root->literal = 1;
        root->op[0] = '#';
    }
    int frame = dst && dst->cached_register < 0;
    int out = dst && !frame ? cached_number(s, dst->cached_register) : 0;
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
        int conversion = dst && !frame ? type_access_size(dst->type_text, 1) : 0;
        if ((conversion == 4 || conversion == -4) &&
            (root->type == integer_type(dst->type_text) || (root->op[0] == '#' && root->literal <= 0x7fffffffU)))
            conversion = 0;
        if (copy_reg(s, out, root->reg, conversion)) return -1;
        if (frame && emit_store_name(s, dst->name)) return -1;
        if (!dst) {
            const char *type = function_return_type(s, s->current_function);
            if ((names_equal(type, "int") || names_equal(type, "unsigned int")) && integer_type(type) == root->type)
                return 2;
        }
    }
    return 1;
}
