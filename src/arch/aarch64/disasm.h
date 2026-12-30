#ifndef NEWOS_ARCH_AARCH64_DISASM_H
#define NEWOS_ARCH_AARCH64_DISASM_H

static void arm_reg(Instruction *ins, unsigned int reg, int wide, int stack) {
    if (reg == 31U) {
        operand(ins, stack ? (wide ? "sp" : "wsp") : (wide ? "xzr" : "wzr"));
    } else {
        operand(ins, wide ? "x" : "w");
        operand_uint(ins, reg);
    }
}

static void arm_imm(Instruction *ins, long long value) {
    operand(ins, value < 0 ? "#-" : "#");
    operand_hex(ins, value < 0 ? 0ULL - (unsigned long long)value : (unsigned long long)value);
}

static void arm_vector(Instruction *ins, const char *kind, unsigned int reg, const char *lanes) {
    operand(ins, kind);
    operand_uint(ins, reg);
    operand(ins, lanes);
}

static int arm_simd(Instruction *ins, unsigned int w) {
    unsigned int rd = w & 31U, rn = (w >> 5) & 31U, rm = (w >> 16) & 31U;
    if ((w & 0xff200c00U) == 0x4c000000U) {
        unsigned int kind = (w >> 12) & 15U;
        unsigned int count = kind == 0 || kind == 2 ? 4U : kind == 4 || kind == 6 ? 3U :
                             kind == 8 || kind == 10 ? 2U : kind == 7 ? 1U : 0U;
        int post = (w >> 23) & 1U, load = (w >> 22) & 1U;
        if (!count || (!post && rm)) return 0;
        static const char names[][4] = {"st1","st2","st3","st4","ld1","ld2","ld3","ld4"};
        ins->mnemonic = names[4U * load + (kind % 4U ? 0U : count - 1U)];
        operand(ins, "{ ");
        for (unsigned int i = 0; i < count; ++i) {
            if (i) operand(ins, ", ");
            arm_vector(ins, "v", (rd + i) & 31U, ".16b");
        }
        operand(ins, " }, [");
        arm_reg(ins, rn, 1, 1);
        operand(ins, "]");
        if (post) {
            operand(ins, ", ");
            if (rm == 31U) arm_imm(ins, count * 16U);
            else arm_reg(ins, rm, 1, 0);
        }
    } else if ((w & 0xffe08c00U) == 0x4e000000U) {
        unsigned int count = 1U + ((w >> 13) & 3U);
        ins->mnemonic = (w & 0x1000U) ? "tbx" : "tbl";
        arm_vector(ins, "v", rd, ".16b");
        operand(ins, ", { ");
        for (unsigned int i = 0U; i < count; ++i) {
            if (i) operand(ins, ", ");
            arm_vector(ins, "v", (rn + i) & 31U, ".16b");
        }
        operand(ins, " }, ");
        arm_vector(ins, "v", rm, ".16b");
    } else if ((w & 0xfffffc00U) == 0x4e010c00U) {
        ins->mnemonic = "dup";
        arm_vector(ins, "v", rd, ".16b");
        operand(ins, ", ");
        arm_reg(ins, rn, 0, 0);
    } else if ((w & 0xfffffc00U) == 0x1e260000U || (w & 0xfffffc00U) == 0x9e660000U) {
        ins->mnemonic = "fmov";
        arm_reg(ins, rd, w >> 31, 0);
        operand(ins, ", ");
        arm_vector(ins, w >> 31 ? "d" : "s", rn, "");
    } else if ((w & 0xffe1fc00U) == 0x0e013c00U) {
        ins->mnemonic = "umov";
        arm_reg(ins, rd, 0, 0);
        operand(ins, ", ");
        arm_vector(ins, "v", rn, ".b[");
        operand_uint(ins, rm >> 1);
        operand(ins, "]");
    } else if ((w & 0xdff8fc00U) == 0x4f00e400U) {
        unsigned int imm = ((w >> 11) & 0xe0U) | rn;
        unsigned long long value = imm;
        int mask = (w >> 29) & 1U;
        if (mask) {
            value = 0;
            for (unsigned int i = 0; i < 8U; ++i) {
                if (imm & (1U << i)) value |= 255ULL << (8U * i);
            }
        }
        ins->mnemonic = "movi";
        arm_vector(ins, "v", rd, mask ? ".2d" : ".16b");
        operand(ins, ", #");
        operand_hex(ins, value);
    } else if ((w & 0xfff8fc00U) == 0x6f080400U || (w & 0xfff8fc00U) == 0x6f085400U) {
        int left = (w & 0x5000U) != 0;
        ins->mnemonic = left ? "sli" : "ushr";
        arm_vector(ins, "v", rd, ".16b");
        operand(ins, ", ");
        arm_vector(ins, "v", rn, ".16b");
        operand(ins, ", #");
        operand_uint(ins, left ? rm - 8U : 16U - rm);
    } else if ((w & 0xfffffc00U) == 0x6e206800U || (w & 0xfffffc00U) == 0x6e703800U ||
               (w & 0xfffffc00U) == 0x6e30a800U) {
        int pair = (w & 0xfffffc00U) == 0x6e206800U, max = (w & 0xfffffc00U) == 0x6e30a800U;
        ins->mnemonic = pair ? "uadalp" : max ? "umaxv" : "uaddlv";
        arm_vector(ins, pair ? "v" : max ? "b" : "s", rd, pair ? ".8h" : "");
        operand(ins, ", ");
        arm_vector(ins, "v", rn, pair || max ? ".16b" : ".8h");
    } else {
        int extract = (w & 0xffe08400U) == 0x6e000000U;
        if (extract) ins->mnemonic = "ext";
        else switch (w & 0xffe0fc00U) {
            case 0x4e201c00U: ins->mnemonic = "and"; break;
            case 0x4e601c00U: ins->mnemonic = "bic"; break;
            case 0x4ea01c00U: ins->mnemonic = rn == rm ? "mov" : "orr"; break;
            case 0x6e201c00U: ins->mnemonic = "eor"; break;
            case 0x6e208c00U: ins->mnemonic = "cmeq"; break;
            case 0x6e203400U: ins->mnemonic = "cmhi"; break;
            case 0x4e208400U: ins->mnemonic = "add"; break;
            case 0x6e208400U: ins->mnemonic = "sub"; break;
            default: return 0;
        }
        arm_vector(ins, "v", rd, ".16b");
        operand(ins, ", ");
        arm_vector(ins, "v", rn, ".16b");
        if ((w & 0xffe0fc00U) != 0x4ea01c00U || rn != rm) {
            operand(ins, ", ");
            arm_vector(ins, "v", rm, ".16b");
        }
        if (extract) {
            operand(ins, ", ");
            arm_imm(ins, (w >> 11) & 15U);
        }
    }
    return 1;
}

/* Decode the rotated, replicated run of ones in a logical immediate. */
static int arm_bitmask(unsigned int w, unsigned long long *result) {
    unsigned int s = (w >> 10) & 63U, n = (w >> 22) & 1U;
    unsigned int width = w >> 31 ? 64U : 32U;
    unsigned int pattern = (n << 6) | (63U ^ s);
    unsigned int size = 64U;
    while (size > pattern) size >>= 1;
    if (size < 2U || size > width) return 0;
    s &= size - 1U;
    if (s == size - 1U) return 0;
    unsigned int rotate = (w >> 16) & (size - 1U);
    unsigned long long bits = (1ULL << (s + 1U)) - 1U;
    if (rotate) bits = (bits >> rotate) | (bits << (size - rotate));
    bits &= ~0ULL >> (64U - size);
    for (; size < width; size *= 2U) bits |= bits << size;
    *result = bits;
    return 1;
}

static void arm_memory(Instruction *ins, unsigned int base, long long offset, unsigned int mode) {
    operand(ins, ", [");
    arm_reg(ins, base, 1, 1);
    if (mode == 1U) operand(ins, "]");
    if (offset || mode == 1U || mode == 3U) {
        operand(ins, ", ");
        arm_imm(ins, offset);
    }
    if (mode != 1U) operand(ins, mode == 3U ? "]!" : "]");
}

static int decode_aarch64(Instruction *ins, unsigned int w, unsigned long long pc) {
    static const char conditions[][3] = {
        "eq","ne","hs","lo","mi","pl","vs","vc","hi","ls","ge","lt","gt","le","al","nv"
    };
    unsigned int rd = w & 31U, rn = (w >> 5) & 31U, rm = (w >> 16) & 31U;
    unsigned int wide = w >> 31, op = (w >> 29) & 3U;
    unsigned int shift = (w >> 22) & 3U, amount = (w >> 10) & 63U;
    unsigned int cond = (w >> 12) & 15U;
    unsigned int branch = w & 0xfffffc1fU;

    if (w == 0xd503201fU) ins->mnemonic = "nop";
    else if (w == 0xd503233fU) ins->mnemonic = "paciasp";
    else if (w == 0xd503237fU) ins->mnemonic = "pacibsp";
    else if (w == 0xd50323bfU) ins->mnemonic = "autiasp";
    else if (w == 0xd50323ffU) ins->mnemonic = "autibsp";
    else if (w == 0xd65f0bffU) ins->mnemonic = "retaa";
    else if (w == 0xd65f0fffU) ins->mnemonic = "retab";
    else if (w == 0xd503245fU) {
        ins->mnemonic = "bti";
        operand(ins, "c");
    } else if (branch == 0xd65f0000U || branch == 0xd61f0000U || branch == 0xd63f0000U) {
        ins->mnemonic = branch == 0xd65f0000U ? "ret" : branch == 0xd61f0000U ? "br" : "blr";
        if (branch != 0xd65f0000U || rn != 30U) arm_reg(ins, rn, 1, 0);
    } else if ((w & 0xffe0001fU) == 0xd4000001U || (w & 0xffe0001fU) == 0xd4200000U) {
        ins->mnemonic = (w & 1U) ? "svc" : "brk";
        arm_imm(ins, (w >> 5) & 0xffffU);
    } else if ((w & 0x7c000000U) == 0x14000000U) {
        ins->mnemonic = wide ? "bl" : "b";
        operand_hex(ins, pc + sign_extend(w & 0x3ffffffU, 26) * 4);
    } else if ((w & 0xff000010U) == 0x54000000U) {
        static const char names[][5] = {
            "b.eq","b.ne","b.hs","b.lo","b.mi","b.pl","b.vs","b.vc",
            "b.hi","b.ls","b.ge","b.lt","b.gt","b.le","b.al","b.nv"
        };
        ins->mnemonic = names[w & 15U];
        operand_hex(ins, pc + sign_extend((w >> 5) & 0x7ffffU, 19) * 4);
    } else if ((w & 0x7e000000U) == 0x34000000U || (w & 0x7e000000U) == 0x36000000U) {
        int test = (w >> 25) & 1U, nz = (w >> 24) & 1U;
        ins->mnemonic = test ? (nz ? "tbnz" : "tbz") : (nz ? "cbnz" : "cbz");
        arm_reg(ins, rd, wide, 0);
        if (test) {
            operand(ins, ", #");
            operand_uint(ins, wide * 32U + ((w >> 19) & 31U));
        }
        operand(ins, ", ");
        long long offset = test ? sign_extend((w >> 5) & 0x3fffU, 14) : sign_extend((w >> 5) & 0x7ffffU, 19);
        operand_hex(ins, pc + offset * 4);
    } else if ((w & 0x1f000000U) == 0x10000000U) {
        long long imm = sign_extend((((w >> 5) & 0x7ffffU) << 2) | op, 21);
        ins->mnemonic = wide ? "adrp" : "adr";
        arm_reg(ins, rd, 1, 0);
        operand(ins, ", ");
        operand_hex(ins, wide ? (pc & ~4095ULL) + imm * 4096 : pc + imm);
    } else if ((w & 0x1f800000U) == 0x12000000U) {
        static const char names[][5] = {"and","orr","eor","ands"};
        unsigned long long mask;
        if (!arm_bitmask(w, &mask)) return 0;
        int test = rd == 31U && op == 3U;
        ins->mnemonic = test ? "tst" : names[op];
        if (!test) {
            arm_reg(ins, rd, wide, op != 3U);
            operand(ins, ", ");
        }
        arm_reg(ins, rn, wide, 0);
        operand(ins, ", #");
        operand_hex(ins, mask);
    } else if ((w & 0x1f800000U) == 0x12800000U) {
        unsigned int hw = (w >> 21) & 3U;
        if (op == 1U || (!wide && hw >= 2U)) return 0;
        ins->mnemonic = op == 0U ? "movn" : op == 2U ? (hw ? "movz" : "mov") : "movk";
        arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        arm_imm(ins, (w >> 5) & 0xffffU);
        if (hw) {
            operand(ins, ", lsl #");
            operand_uint(ins, hw * 16U);
        }
    } else if ((w & 0x1fe00000U) == 0x0b200000U) {
        static const char extensions[][5] = {"uxtb","uxth","uxtw","uxtx","sxtb","sxth","sxtw","sxtx"};
        static const char names[][5] = {"add","adds","sub","subs"};
        unsigned int ext = amount >> 3, bits = amount & 7U;
        if (bits > 4U) return 0;
        if (rd == 31U && (op & 1U)) ins->mnemonic = op == 1U ? "cmn" : "cmp";
        else {
            ins->mnemonic = names[op];
            arm_reg(ins, rd, wide, !(op & 1U));
            operand(ins, ", ");
        }
        arm_reg(ins, rn, wide, 1);
        operand(ins, ", ");
        arm_reg(ins, rm, wide && (ext & 3U) == 3U, 0);
        operand(ins, ", ");
        operand(ins, extensions[ext]);
        if (bits) {
            operand(ins, " #");
            operand_uint(ins, bits);
        }
    } else if ((w & 0x1f800000U) == 0x11000000U || (w & 0x1f200000U) == 0x0b000000U ||
               (w & 0x1f000000U) == 0x0a000000U) {
        static const char arithmetic[][5] = {"add","adds","sub","subs"};
        static const char logical[][5] = {"and","orr","eor","ands","bic","orn","eon","bics"};
        static const char shifts[][4] = {"lsl","lsr","asr","ror"};
        int imm = (w >> 28) & 1U;
        int logic = (w & 0x1f000000U) == 0x0a000000U;
        unsigned int inv = logic ? (w >> 21) & 1U : 0U;
        unsigned int constant = (w >> 10) & 4095U;
        int compare = rd == 31U && (logic ? op == 3U && !inv : (op & 1U));
        int move = logic ? op == 1U && !inv && rn == 31U && !shift && !amount :
                   imm && !op && !constant && !shift && (rd == 31U || rn == 31U);
        if (!imm && ((!wide && amount >= 32U) || (!logic && shift == 3U))) return 0;
        ins->mnemonic = logic ? logical[op + 4U * inv] : arithmetic[op];
        if (compare) ins->mnemonic = logic ? "tst" : op == 3U ? "cmp" : "cmn";
        if (move) ins->mnemonic = "mov";
        if (!compare) {
            arm_reg(ins, rd, wide, imm && !(op & 1U));
            operand(ins, ", ");
        }
        if (!move || imm) {
            arm_reg(ins, rn, wide, imm);
            if (move) return 1;
            operand(ins, ", ");
        }
        if (imm) {
            arm_imm(ins, constant);
            if (shift) operand(ins, ", lsl #12");
        } else {
            arm_reg(ins, rm, wide, 0);
            if (amount || shift) {
                operand(ins, ", ");
                operand(ins, shifts[shift]);
                operand(ins, " #");
                operand_uint(ins, amount);
            }
        }
    } else if ((w & 0x1f800000U) == 0x13000000U) {
        unsigned int r = (w >> 16) & 63U, top = wide ? 63U : 31U;
        if (op == 3U || ((w >> 22) & 1U) != wide || r > top || amount > top) return 0;
        ins->mnemonic = op == 0 ? "sbfm" : op == 1 ? "bfm" : "ubfm";
        if (amount == top && op != 1U) ins->mnemonic = op ? "lsr" : "asr";
        else if (op == 2U && amount + 1U == r) ins->mnemonic = "lsl";
        else if (!op && wide && !r && amount == 31U) ins->mnemonic = "sxtw";
        arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        if (!op && wide && !r && amount == 31U) {
            arm_reg(ins, rn, 0, 0);
            return 1;
        }
        arm_reg(ins, rn, wide, 0);
        operand(ins, ", #");
        if (op == 2U && amount + 1U == r) operand_uint(ins, top + 1U - r);
        else {
            operand_uint(ins, r);
            if (op == 1U || amount != top) {
                operand(ins, ", #");
                operand_uint(ins, amount);
            }
        }
    } else if ((w & 0x7fe0f000U) == 0x1ac02000U) {
        static const char shifts[][4] = {"lsl","lsr","asr","ror"};
        ins->mnemonic = shifts[amount & 3U];
        arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        arm_reg(ins, rn, wide, 0);
        operand(ins, ", ");
        arm_reg(ins, rm, wide, 0);
    } else if ((w & 0x3fe00410U) == 0x3a400000U) {
        ins->mnemonic = (w >> 30) & 1U ? "ccmp" : "ccmn";
        arm_reg(ins, rn, wide, 0);
        operand(ins, ", ");
        if (w & 0x800U) arm_imm(ins, rm);
        else arm_reg(ins, rm, wide, 0);
        operand(ins, ", ");
        arm_imm(ins, rd);
        operand(ins, ", ");
        operand(ins, conditions[cond]);
    } else if ((w & 0x7fe0f800U) == 0x1ac00800U || (w & 0x7fe00000U) == 0x1b000000U ||
               (w & 0xff608000U) == 0x9b200000U) {
        unsigned int ra = (w >> 10) & 31U;
        int multiply = (w >> 24) & 1U;
        int widening = multiply && (w & 0x200000U);
        if (widening) ins->mnemonic = w & 0x800000U ? (ra == 31 ? "umull" : "umaddl") :
                                                      (ra == 31 ? "smull" : "smaddl");
        else if (multiply) ins->mnemonic = w & 0x8000U ? (ra == 31 ? "mneg" : "msub") : (ra == 31 ? "mul" : "madd");
        else ins->mnemonic = w & 0x400U ? "sdiv" : "udiv";
        arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        arm_reg(ins, rn, wide && !widening, 0);
        operand(ins, ", ");
        arm_reg(ins, rm, wide && !widening, 0);
        if (multiply && ra != 31U) {
            operand(ins, ", ");
            arm_reg(ins, ra, wide, 0);
        }
    } else if ((w & 0x3fe00800U) == 0x1a800000U) {
        static const char names[][6] = {"csel","csinc","csinv","csneg"};
        unsigned int kind = op + (amount & 1U);
        ins->mnemonic = names[kind];
        arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        if (rn == rm && kind && cond < 14U) {
            cond ^= 1U;
            if (rn == 31U && kind != 3U) ins->mnemonic = kind == 1U ? "cset" : "csetm";
            else {
                ins->mnemonic = kind == 1U ? "cinc" : kind == 2U ? "cinv" : "cneg";
                arm_reg(ins, rn, wide, 0);
                operand(ins, ", ");
            }
        } else {
            arm_reg(ins, rn, wide, 0);
            operand(ins, ", ");
            arm_reg(ins, rm, wide, 0);
            operand(ins, ", ");
        }
        operand(ins, conditions[cond]);
    } else if ((w & 0xbfbffc00U) == 0x889ffc00U) {
        ins->mnemonic = (w & 0x400000U) ? "ldar" : "stlr";
        arm_reg(ins, rd, w >> 30 == 3U, 0);
        arm_memory(ins, rn, 0, 0);
    } else if ((w & 0x3a000000U) == 0x28000000U) {
        unsigned int mode = (w >> 23) & 3U;
        int load = (w >> 22) & 1U;
        unsigned int vector = (w >> 26) & 1U, size = w >> 30;
        if (size == 3U || (!vector && size == 1U)) return 0;
        ins->mnemonic = mode ? (load ? "ldp" : "stp") : (load ? "ldnp" : "stnp");
        const char *kind = size == 2U ? "q" : size ? "d" : "s";
        if (vector) arm_vector(ins, kind, rd, "");
        else arm_reg(ins, rd, wide, 0);
        operand(ins, ", ");
        if (vector) arm_vector(ins, kind, amount & 31U, "");
        else arm_reg(ins, amount & 31U, wide, 0);
        arm_memory(ins, rn, sign_extend((w >> 15) & 127U, 7) * (4U << (vector ? size : wide)), mode);
    } else if ((w & 0x3b000000U) == 0x39000000U || (w & 0x3b200000U) == 0x38000000U ||
               (w & 0x3b200c00U) == 0x38200800U) {
        static const char normal[][7] = {"strb","strh","str","str","ldrb","ldrh","ldr","ldr",
                                          "ldrsb","ldrsh","ldrsw","","ldrsb","ldrsh"};
        static const char unscaled[][7] = {"sturb","sturh","stur","stur","ldurb","ldurh","ldur","ldur",
                                            "ldursb","ldursh","ldursw","","ldursb","ldursh"};
        static const char kinds[][2] = {"b","h","s","d","q"};
        unsigned int size = w >> 30, mode = (w >> 10) & 3U;
        int scaled = (w >> 24) & 1U, vector = (w >> 26) & 1U;
        if (!scaled && mode == 2U && !(w & 0x200000U)) return 0;
        if (vector) {
            if (shift > 1U && size) return 0;
            if (shift > 1U) size = 4U;
            ins->mnemonic = (scaled || mode ? normal : unscaled)[2U + (shift & 1U) * 4U];
            arm_vector(ins, kinds[size], rd, "");
        } else {
            if ((shift == 2U && size == 3U) || (shift == 3U && size >= 2U)) return 0;
            ins->mnemonic = (scaled || mode ? normal : unscaled)[size + shift * 4U];
            arm_reg(ins, rd, size == 3U || shift == 2U, 0);
        }
        if (!scaled && mode == 2U) {
            unsigned int ext = (w >> 13) & 7U;
            if (!(ext & 2U)) return 0;
            operand(ins, ", [");
            arm_reg(ins, rn, 1, 1);
            operand(ins, ", ");
            arm_reg(ins, rm, ext & 1U, 0);
            if (ext != 3U || (w & 0x1000U)) {
                operand(ins, ext == 2U ? ", uxtw" : ext == 3U ? ", lsl" : ext == 6U ? ", sxtw" : ", sxtx");
                if (w & 0x1000U) {
                    operand(ins, " #");
                    operand_uint(ins, size);
                }
            }
            operand(ins, "]");
            return 1;
        }
        long long offset = scaled ? (long long)(((w >> 10) & 4095U) << size) : sign_extend((w >> 12) & 511U, 9);
        arm_memory(ins, rn, offset, scaled ? 0U : mode);
    } else if ((w & 0xbf000000U) == 0x18000000U) {
        ins->mnemonic = "ldr";
        arm_reg(ins, rd, (w >> 30) & 1U, 0);
        operand(ins, ", ");
        operand_hex(ins, pc + sign_extend((w >> 5) & 0x7ffffU, 19) * 4);
    } else return arm_simd(ins, w);
    return 1;
}

#endif
