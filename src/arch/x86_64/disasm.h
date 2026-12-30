#ifndef NEWOS_ARCH_X86_64_DISASM_H
#define NEWOS_ARCH_X86_64_DISASM_H

typedef struct {
    const unsigned char *data;
    size_t size, pos;
    unsigned int rex;
    int truncated;
} X86Reader;

static unsigned long long x86_read(X86Reader *r, size_t bytes) {
    if (bytes > r->size - r->pos) {
        r->truncated = 1;
        return 0;
    }
    const unsigned char *data = r->data + r->pos;
    r->pos += bytes;
    if (bytes == 1U) return data[0];
    if (bytes == 2U) return tool_read_u16_le(data);
    if (bytes == 4U) return tool_read_u32_le(data);
    return tool_read_u64_le(data);
}

static void x86_reg(Instruction *ins, unsigned int n, unsigned int width, unsigned int rex) {
    static const char names[][16][5] = {
        {"al","cl","dl","bl","spl","bpl","sil","dil","r8b","r9b","r10b","r11b","r12b","r13b","r14b","r15b"},
        {"ax","cx","dx","bx","sp","bp","si","di","r8w","r9w","r10w","r11w","r12w","r13w","r14w","r15w"},
        {"eax","ecx","edx","ebx","esp","ebp","esi","edi","r8d","r9d","r10d","r11d","r12d","r13d","r14d","r15d"},
        {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"}
    };
    static const char high[][3] = {"ah","ch","dh","bh"};
    if (width == 16U) {
        operand(ins, "xmm");
        operand_uint(ins, n);
    } else if (width == 1U && !rex && n >= 4U && n < 8U) operand(ins, high[n - 4U]);
    else operand(ins, names[width == 8U ? 3 : width == 4U ? 2 : width == 2U ? 1 : 0][n]);
}

static void x86_rm(Instruction *ins, X86Reader *r, unsigned int modrm, unsigned int width, int lea) {
    unsigned int mod = modrm >> 6, rm = modrm & 7U;
    if (mod == 3U) {
        x86_reg(ins, rm + 8U * (r->rex & 1U), width, r->rex);
        return;
    }
    if (!lea) {
        operand(ins, width == 16U ? "xmmword ptr " : width == 8U ? "qword ptr " :
                     width == 4U ? "dword ptr " : width == 2U ? "word ptr " : "byte ptr ");
    }
    operand(ins, "[");
    unsigned int sib = rm == 4U ? (unsigned int)x86_read(r, 1U) : 0U;
    unsigned int base = rm == 4U ? sib & 7U : rm;
    int no_base = !mod && base == 5U;
    int term = 0;
    if (!no_base) {
        x86_reg(ins, base + 8U * (r->rex & 1U), 8U, r->rex);
        term = 1;
    } else if (rm != 4U) {
        operand(ins, "rip");
        term = 1;
    }
    if (rm == 4U) {
        unsigned int index = ((sib >> 3) & 7U) + ((r->rex & 2U) << 2);
        if (index != 4U) {
            if (term) operand(ins, " + ");
            x86_reg(ins, index, 8U, r->rex);
            if (sib >> 6) {
                operand(ins, "*");
                operand_uint(ins, 1U << (sib >> 6));
            }
            term = 1;
        }
    }
    if (mod || no_base) {
        unsigned int bytes = mod == 1U ? 1U : 4U;
        long long disp = sign_extend((unsigned int)x86_read(r, bytes), bytes * 8U);
        if (disp || !term) {
            if (term) operand(ins, disp < 0 ? " - " : " + ");
            else if (disp < 0) operand(ins, "-");
            operand_hex(ins, (unsigned long long)(disp < 0 ? -disp : disp));
        }
    }
    operand(ins, "]");
}

static size_t decode_x86_64(Instruction *ins, const unsigned char *data, size_t size, unsigned long long pc) {
    static const char alu[][4] = {"add","or","adc","sbb","and","sub","xor","cmp"};
    static const char branches[][5] = {
        "jo","jno","jb","jae","je","jne","jbe","ja","js","jns","jp","jnp","jl","jge","jle","jg"
    };
    static const char sets[][7] = {
        "seto","setno","setb","setae","sete","setne","setbe","seta",
        "sets","setns","setp","setnp","setl","setge","setle","setg"
    };
    static const char moves[][8] = {
        "cmovo","cmovno","cmovb","cmovae","cmove","cmovne","cmovbe","cmova",
        "cmovs","cmovns","cmovp","cmovnp","cmovl","cmovge","cmovle","cmovg"
    };
    X86Reader r = {data, size, 0U, 0U, 0};
    unsigned int op = (unsigned int)x86_read(&r, 1U);
    if (op == 0xf3U && size >= 4U && data[1] == 0x0fU && data[2] == 0x1eU && data[3] == 0xfaU) {
        ins->mnemonic = "endbr64";
        return 4U;
    }
    int repeat = op == 0xf3U;
    if (repeat) op = (unsigned int)x86_read(&r, 1U);
    int word = op == 0x66U;
    while (op == 0x66U) op = (unsigned int)x86_read(&r, 1U);
    int cs = op == 0x2eU;
    if (cs) op = (unsigned int)x86_read(&r, 1U);
    if (op >= 0x40U && op <= 0x4fU) {
        r.rex = op;
        op = (unsigned int)x86_read(&r, 1U);
    }
    unsigned int width = r.rex & 8U ? 8U : word ? 2U : 4U;
    unsigned int reg = (op & 7U) + ((r.rex & 1U) << 3);
    if (op == 0x0fU) op = 0x100U | (unsigned int)x86_read(&r, 1U);
    if (r.truncated || (cs && op != 0x11fU)) return 0U;
    if (repeat && op != 0x16fU && op != 0x17fU && op != 0x110U && op != 0x111U) {
        if (op == 0x90U) ins->mnemonic = "pause";
        else if (op == 0xc3U) ins->mnemonic = "ret";
        else if (op == 0xa4U || op == 0xa5U || op == 0xaaU || op == 0xabU) {
            ins->mnemonic = "rep";
            if (op == 0xa4U) operand(ins, "movsb");
            if (op == 0xaaU) operand(ins, "stosb");
            if (op == 0xa5U) operand(ins, width == 8U ? "movsq" : word ? "movsw" : "movsd");
            if (op == 0xabU) operand(ins, width == 8U ? "stosq" : word ? "stosw" : "stosd");
        } else return 0U;
        return r.pos;
    }

    if (op == 0x90U && !(r.rex & 1U)) ins->mnemonic = "nop";
    else if (op == 0xc3U) ins->mnemonic = "ret";
    else if (op == 0xc2U) {
        ins->mnemonic = "ret";
        operand_hex(ins, x86_read(&r, 2U));
    } else if (op == 0xc9U) ins->mnemonic = "leave";
    else if (op == 0xccU) ins->mnemonic = "int3";
    else if (op == 0x105U) ins->mnemonic = "syscall";
    else if (op == 0x10bU) ins->mnemonic = "ud2";
    else if (op == 0x131U) ins->mnemonic = "rdtsc";
    else if (op == 0x99U) ins->mnemonic = width == 8U ? "cqo" : word ? "cwd" : "cdq";
    else if (op == 0x98U) ins->mnemonic = width == 8U ? "cdqe" : word ? "cbw" : "cwde";
    else if (op >= 0x50U && op <= 0x5fU) {
        ins->mnemonic = op < 0x58U ? "push" : "pop";
        x86_reg(ins, reg, word ? 2U : 8U, r.rex);
    } else if (op >= 0xb0U && op <= 0xbfU) {
        if (op < 0xb8U) width = 1U;
        ins->mnemonic = width == 8U ? "movabs" : "mov";
        x86_reg(ins, reg, width, r.rex);
        operand(ins, ", ");
        operand_hex(ins, x86_read(&r, width));
    } else if (op == 0xe8U || op == 0xe9U || op == 0xebU ||
               (op & 0x1f0U) == 0x70U || (op & 0x1f0U) == 0x180U) {
        unsigned int bytes = op == 0xebU || op < 0x80U ? 1U : 4U;
        long long offset = sign_extend((unsigned int)x86_read(&r, bytes), bytes * 8U);
        ins->mnemonic = op == 0xe8U ? "call" : op == 0xe9U || op == 0xebU ? "jmp" : branches[op & 15U];
        operand_hex(ins, pc + r.pos + offset);
    } else if (op == 0x68U || op == 0x6aU || (op < 0x40U && (op & 6U) == 4U) || op == 0xa8U || op == 0xa9U) {
        unsigned int bytes = word ? 2U : 4U;
        if (op == 0x68U || op == 0x6aU) {
            ins->mnemonic = "push";
            if (op == 0x6aU) bytes = 1U;
        } else {
            ins->mnemonic = op >= 0xa8U ? "test" : alu[op >> 3];
            if (!(op & 1U)) width = 1U;
            bytes = width > 4U ? 4U : width;
            x86_reg(ins, 0, width, r.rex);
            operand(ins, ", ");
        }
        unsigned int raw = (unsigned int)x86_read(&r, bytes);
        if (op == 0x68U || op == 0x6aU || width == 8U) {
            long long value = sign_extend(raw, bytes * 8U);
            if (value < 0) operand(ins, "-");
            operand_hex(ins, (unsigned long long)(value < 0 ? -value : value));
        } else operand_hex(ins, raw);
    } else {
        unsigned int modrm = (unsigned int)x86_read(&r, 1U);
        unsigned int group = (modrm >> 3) & 7U;
        unsigned int src = group + ((r.rex & 4U) << 1);
        unsigned int rm_width = width, immediate = 0U;
        int reg_first = 0, single = 0, cl = 0, one = 0;
        if (r.truncated) return 0U;
        if ((op < 0x40U && (op & 7U) < 4U) || (op >= 0x88U && op <= 0x8bU) ||
            (op >= 0x84U && op <= 0x87U)) {
            ins->mnemonic = op < 0x40U ? alu[op >> 3] : op >= 0x88U ? "mov" : op >= 0x86U ? "xchg" : "test";
            if (!(op & 1U)) width = rm_width = 1U;
            reg_first = (op & 2U) && (op < 0x40U || op >= 0x88U);
        } else if (op == 0x1a3U || op == 0x1abU || op == 0x1b3U || op == 0x1bbU ||
                   (op == 0x1baU && group >= 4U)) {
            static const char bits[][4] = {"bt","bts","btr","btc"};
            ins->mnemonic = bits[op == 0x1baU ? group - 4U : (op >> 3) & 3U];
            if (op == 0x1baU) immediate = single = 1;
        } else if (op == 0x1bcU || op == 0x1bdU) {
            ins->mnemonic = op == 0x1bcU ? "bsf" : "bsr";
            reg_first = 1;
        } else if (!word && repeat && (op == 0x110U || op == 0x111U)) {
            ins->mnemonic = "movss";
            width = 16U;
            rm_width = modrm < 0xc0U ? 4U : 16U;
            reg_first = op == 0x110U;
        } else if (!word && (op == 0x110U || op == 0x111U || op == 0x128U || op == 0x129U || op == 0x157U)) {
            ins->mnemonic = op == 0x157U ? "xorps" : op < 0x128U ? "movups" : "movaps";
            width = rm_width = 16U;
            reg_first = op == 0x157U || !(op & 1U);
        } else if ((word || repeat) && (op == 0x16fU || op == 0x17fU)) {
            ins->mnemonic = repeat ? "movdqu" : "movdqa";
            width = rm_width = 16U;
            reg_first = op != 0x17fU;
        } else if (word && (op == 0x1efU || op == 0x176U || op == 0x162U || op == 0x16cU ||
                            op == 0x1dfU || op == 0x1d4U)) {
            ins->mnemonic = op == 0x1efU ? "pxor" : op == 0x176U ? "pcmpeqd" : op == 0x162U ? "punpckldq" :
                            op == 0x16cU ? "punpcklqdq" : op == 0x1dfU ? "pandn" : "paddq";
            width = rm_width = 16U;
            reg_first = 1;
        } else if (word && op == 0x1d6U) {
            ins->mnemonic = "movq";
            width = 16U;
            rm_width = modrm < 0xc0U ? 8U : 16U;
        } else if (modrm >= 0xc0U && (op == 0x150U || (word && op == 0x1c5U))) {
            ins->mnemonic = op == 0x1c5U ? "pextrw" : word ? "movmskpd" : "movmskps";
            width = 4U;
            rm_width = 16U;
            reg_first = 1;
            immediate = op == 0x1c5U;
        } else if (word && (op == 0x16eU || op == 0x17eU)) {
            ins->mnemonic = width == 8U ? "movq" : "movd";
            rm_width = width == 8U ? 8U : 4U;
            width = 16U;
            reg_first = op == 0x16eU;
        } else if (op == 0x8dU && modrm < 0xc0U) {
            ins->mnemonic = "lea";
            reg_first = 1;
        } else if (op == 0x63U && width == 8U) {
            ins->mnemonic = "movsxd";
            rm_width = 4U;
            reg_first = 1;
        } else if (op == 0x1b6U || op == 0x1b7U || op == 0x1beU || op == 0x1bfU) {
            ins->mnemonic = op & 8U ? "movsx" : "movzx";
            rm_width = (op & 1U) + 1U;
            reg_first = 1;
        } else if (op == 0x1afU || op == 0x69U || op == 0x6bU) {
            ins->mnemonic = "imul";
            reg_first = 1;
            if (op != 0x1afU) immediate = op == 0x6bU ? 1U : width == 2U ? 2U : 4U;
        } else if ((op & 0x1f0U) == 0x140U) {
            ins->mnemonic = moves[op & 15U];
            reg_first = 1;
        } else if ((op & 0x1f0U) == 0x190U) {
            ins->mnemonic = sets[op & 15U];
            single = 1;
            rm_width = 1U;
        } else if (op == 0x80U || op == 0x81U || op == 0x83U || ((op == 0xc6U || op == 0xc7U) && !group)) {
            ins->mnemonic = op >= 0xc6U ? "mov" : alu[group];
            if (!(op & 1U)) rm_width = 1U;
            immediate = op == 0x83U ? 1U : rm_width > 4U ? 4U : rm_width;
            single = 1;
        } else if (op == 0xffU || op == 0xfeU) {
            if (group <= 1U) ins->mnemonic = group ? "dec" : "inc";
            else if (op == 0xffU && (group == 2U || group == 4U || group == 6U)) {
                ins->mnemonic = group == 2U ? "call" : group == 4U ? "jmp" : "push";
                rm_width = group == 6U && word ? 2U : 8U;
            } else return 0U;
            if (op == 0xfeU) rm_width = 1U;
            single = 1;
        } else if (op == 0xf6U || op == 0xf7U) {
            static const char names[][6] = {"test","","not","neg","mul","imul","div","idiv"};
            if (group == 1U) return 0U;
            ins->mnemonic = names[group];
            if (op == 0xf6U) rm_width = 1U;
            if (!group) immediate = rm_width > 4U ? 4U : rm_width;
            single = 1;
        } else if (op == 0xc0U || op == 0xc1U || (op >= 0xd0U && op <= 0xd3U)) {
            static const char shifts[][4] = {"rol","ror","rcl","rcr","shl","shr","shl","sar"};
            ins->mnemonic = shifts[group];
            if (!(op & 1U)) rm_width = 1U;
            single = 1;
            immediate = op < 0xd0U;
            one = op == 0xd0U || op == 0xd1U;
            cl = op >= 0xd2U;
        } else if (op == 0x11fU && !group) {
            ins->mnemonic = "nop";
            single = 1;
        } else return 0U;
        if (reg_first) {
            x86_reg(ins, src, width, r.rex);
            operand(ins, ", ");
        }
        x86_rm(ins, &r, modrm, rm_width, op == 0x8dU);
        if (!reg_first && !single) {
            operand(ins, ", ");
            x86_reg(ins, src, width, r.rex);
        }
        if (cl) operand(ins, ", cl");
        if (one) operand(ins, ", 1");
        if (immediate) {
            operand(ins, ", ");
            unsigned int raw = (unsigned int)x86_read(&r, immediate);
            if (op == 0x83U || op == 0x6bU || (immediate == 4U && width == 8U)) {
                long long signed_value = sign_extend(raw, immediate * 8U);
                if (signed_value < 0) operand(ins, "-");
                operand_hex(ins, (unsigned long long)(signed_value < 0 ? -signed_value : signed_value));
            } else operand_hex(ins, raw);
        }
    }
    return r.truncated ? 0U : r.pos;
}

#endif
