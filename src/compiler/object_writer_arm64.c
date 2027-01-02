/* A64 object sink, including the text reader for explicit assembly and fallback forms. */
#include "object_writer_internal.h"
#include "backend_arm64.h"
#include "tool_util.h"

enum {
    ARM_ABS64 = 257, ARM_PAGE = 275, ARM_PAGEOFF = 277, ARM_BYTE = 278,
    ARM_CALL = 283, ARM_HALF = 284, ARM_WORD = 285, ARM_DOUBLE = 286
};
enum { MACH_ABS = 0, MACH_CALL = 2, MACH_PAGE = 3, MACH_PAGEOFF = 4, MACH_GOT = 5, MACH_GOTOFF = 6 };

typedef struct {
    ObjectAssembler *a;
    int darwin;
    int read_instructions;
    int subsections;
    int literals;
    size_t literal_start;
    unsigned int local[10];
    unsigned int alignment[4];
} ArmObject;

static int eq(const char *a, const char *b) {
    return rt_strcmp(a, b) == 0;
}

static int number(const char *s, uint64_t *value) {
    if (*s == '#') ++s;
    int negative = *s == '-';
    if (negative) ++s;
    if (s[0] == '0' && s[1] == 'x') {
        s += 2;
        *value = 0;
        if (!*s) return -1;
        while (*s) {
            unsigned int d;
            if (*s >= '0' && *s <= '9') d = *s - '0';
            else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
            else return -1;
            if (*value >> 60) return -1;
            *value = (*value << 4) | d;
            ++s;
        }
    } else if (rt_parse_uint(s, value)) return -1;
    if (negative) *value = 0ULL - *value;
    return 0;
}

static int reg(const char *s) {
    if (eq(s, "sp") || eq(s, "xzr") || eq(s, "wzr")) return 31;
    if ((*s != 'x' && *s != 'w' && *s != 'd') || s[1] < '0' || s[1] > '9') return -1;
    int n = s[1] - '0';
    if (!s[2]) return n;
    if (s[2] < '0' || s[2] > '9' || s[3]) return -1;
    n = n * 10 + s[2] - '0';
    return n < 31 ? n : -1;
}

static int word(ObjectAssembler *a, uint32_t instruction) {
    if (a->text_size > sizeof(a->text) - 4) return -1;
    tool_store_u32_le(a->text + a->text_size, instruction);
    a->text_size += 4;
    return 0;
}

static int symbol_relocation(ArmObject *obj, const char *name, unsigned int elf, unsigned int mach) {
    ObjectAssembler *a = obj->a;
    if (!*name || rt_strlen(name) >= COMPILER_IR_NAME_CAPACITY) return -1;
    int index = object_writer_get_symbol(a, name);
    if (index < 0) return -1;
    if (elf == ARM_CALL) a->symbols[index].is_function = 1;
    return object_writer_add_relocation(a, a->current_section, name,
        a->current_section == OBJECT_SECTION_TEXT ? a->text_size : a->data_size, obj->darwin ? mach : elf, 0);
}

static int relocation(ArmObject *obj, char *name, unsigned int elf, unsigned int mach) {
    if (!rt_strncmp(name, ":lo12:", 6)) name += 6;
    char *p = name;
    while (*p && *p != '@') ++p;
    if (*p) {
        if (!obj->darwin) return -1;
        if (eq(p, "@GOTPAGE")) mach = MACH_GOT;
        else if (eq(p, "@GOTPAGEOFF")) mach = MACH_GOTOFF;
        else if (!eq(p, "@PAGE") && !eq(p, "@PAGEOFF")) return -1;
        *p = '\0';
    }
    return symbol_relocation(obj, name, elf, mach);
}

static void numeric_label(ArmObject *obj, unsigned int digit, int forward, char *out) {
    out[0] = '$';
    out[1] = (char)('0' + digit);
    rt_unsigned_to_string(obj->local[digit] + forward, out + 2, 30);
}

static int branch(ArmObject *obj, const char *name, unsigned int bits, uint32_t opcode) {
    char local[32];
    if (name[0] >= '0' && name[0] <= '9' && (name[1] == 'b' || name[1] == 'f') && !name[2]) {
        numeric_label(obj, name[0] - '0', name[1] == 'f', local);
        name = local;
    }
    if (rt_strlen(name) >= sizeof(obj->a->fixups[0].name) ||
        object_writer_add_fixup(obj->a, name, obj->a->text_size, bits, 0)) return -1;
    return word(obj->a, opcode);
}

static int arm_word(void *context, unsigned int opcode, ArmFixup fixup, const char *symbol) {
    ArmObject *obj = context;
    ObjectAssembler *a = obj->a;
    if (a->current_section == OBJECT_SECTION_TEXT && opcode) {
        if (fixup == ARM_FIX_NONE) {
            if (!word(a, opcode)) return 0;
        } else if (fixup == ARM_FIX_BRANCH19 || fixup == ARM_FIX_BRANCH26) {
            if (!branch(obj, symbol, fixup == ARM_FIX_BRANCH19 ? 19 : 26, opcode)) return 0;
        } else {
            unsigned int elf = fixup == ARM_FIX_CALL ? ARM_CALL : fixup == ARM_FIX_PAGE ? ARM_PAGE : ARM_PAGEOFF;
            unsigned int mach = fixup == ARM_FIX_CALL ? MACH_CALL : fixup == ARM_FIX_PAGE ? MACH_PAGE :
                                fixup == ARM_FIX_GOT ? MACH_GOT : fixup == ARM_FIX_GOTOFF ? MACH_GOTOFF : MACH_PAGEOFF;
            if (!symbol_relocation(obj, symbol, elf, mach) && !word(a, opcode)) return 0;
        }
    }
    if (!a->writer->error_message[0]) object_writer_set_error(a->writer, "cannot emit AArch64 instruction");
    return -1;
}

static int fix_branches(ArmObject *obj) {
    ObjectAssembler *a = obj->a;
    for (size_t i = 0; i < a->fixup_count; ++i) {
        ObjectFixup *f = &a->fixups[i];
        int index = object_writer_find_label(a, f->name);
        if (index < 0 || a->labels[index].fragment != f->fragment) return -1;
        long long delta = (long long)a->labels[index].offset - (long long)f->offset;
        long long limit = 1LL << (f->type + 1);
        if (delta % 4 || delta < -limit || delta >= limit) return -1;
        unsigned char *p = a->text + f->offset;
        unsigned int imm = (unsigned int)(delta / 4) & ((1U << f->type) - 1);
        tool_store_u32_le(p, tool_read_u32_le(p) | (imm << (f->type == 19 ? 5 : 0)));
    }
    /* Resolve same-section calls unless the linker may split the section
       or interpose another definition. */
    size_t live = 0;
    for (size_t i = 0; i < a->reloc_count; ++i) {
        ObjectRelocation *r = &a->relocs[i];
        if (r->type == (obj->darwin ? MACH_CALL : ARM_CALL) && !obj->subsections) {
            int index = object_writer_find_symbol(a, r->name);
            if (index < 0) return -1;
            ObjectSymbol *s = &a->symbols[index];
            if (s->section == OBJECT_SECTION_TEXT && s->fragment == r->fragment && (obj->darwin || !s->global)) {
                long long delta = (long long)s->offset - (long long)r->offset;
                if (delta % 4 || delta < -134217728 || delta >= 134217728) return -1;
                tool_store_u32_le(a->text + r->offset, 0x94000000U | ((uint32_t)(delta / 4) & 0x3ffffffU));
                continue;
            }
        }
        if (i != live) a->relocs[live] = *r;
        ++live;
    }
    a->reloc_count = live;
    return 0;
}

static int define_label(ArmObject *obj, char *name) {
    ObjectAssembler *a = obj->a;
    char local[32];
    if (a->current_section == OBJECT_SECTION_TEXT && (name[0] == '.' ||
        (obj->darwin && name[0] == 'L') || (name[0] >= '0' && name[0] <= '9' && !name[1]))) {
        if (name[0] >= '0' && name[0] <= '9') {
            unsigned int digit = name[0] - '0';
            ++obj->local[digit];
            numeric_label(obj, digit, 0, local);
            name = local;
        }
        if (rt_strlen(name) >= sizeof(a->labels[0].name) || object_writer_find_label(a, name) >= 0) return -1;
        return object_writer_add_label(a, name, OBJECT_SECTION_TEXT, a->text_size);
    }
    if (!a->current_section || rt_strlen(name) >= COMPILER_IR_NAME_CAPACITY) return -1;
    int index = object_writer_get_symbol(a, name);
    if (index < 0 || a->symbols[index].defined) return -1;
    ObjectSymbol *s = &a->symbols[index];
    s->defined = 1;
    s->section = a->current_section;
    s->fragment = a->active[s->section];
    s->is_function = s->section == OBJECT_SECTION_TEXT;
    s->offset = s->is_function ? a->text_size : s->section == OBJECT_SECTION_DATA ? a->data_size : a->bss_size;
    return 0;
}

static int pad(ArmObject *obj, size_t bytes) {
    ObjectAssembler *a = obj->a;
    if (a->current_section == OBJECT_SECTION_BSS) {
        if (bytes > (size_t)-1 - a->bss_size) return -1;
        a->bss_size += bytes;
    } else if (a->current_section == OBJECT_SECTION_DATA) {
        if (bytes > sizeof(a->data) - a->data_size) return -1;
        rt_memset(a->data + a->data_size, 0, bytes);
        a->data_size += bytes;
    } else {
        if (a->current_section != OBJECT_SECTION_TEXT || bytes % 4) return -1;
        for (size_t i = 0; i < bytes; i += 4) if (word(a, 0xd503201fU)) return -1;
    }
    return 0;
}

static int directive(ArmObject *obj, char *op, char *arg) {
    ObjectAssembler *a = obj->a;
    uint64_t value;
    if (eq(op, ".text")) return object_writer_section(a, op, OBJECT_SECTION_TEXT);
    else if (eq(op, ".data")) return obj->literals ? -1 : object_writer_section(a, op, OBJECT_SECTION_DATA);
    else if (obj->darwin && eq(op, ".const")) {
        if (!obj->literals) obj->literal_start = a->data_size;
        obj->literals = 1;
        return object_writer_section(a, ".data", OBJECT_SECTION_DATA);
    }
    else if (eq(op, ".bss")) return object_writer_section(a, op, OBJECT_SECTION_BSS);
    else if (eq(op, ".section") && !obj->darwin) {
        ObjectSection kind = !rt_strncmp(arg, ".text.", 6) ? OBJECT_SECTION_TEXT :
                             !rt_strncmp(arg, ".bss.", 5) ? OBJECT_SECTION_BSS :
                             !rt_strncmp(arg, ".data.", 6) || !rt_strncmp(arg, ".rodata.", 8)
                                 ? OBJECT_SECTION_DATA : OBJECT_SECTION_NONE;
        return object_writer_section(a, arg, kind);
    }
    else if (eq(op, ".subsections_via_symbols")) obj->subsections = 1;
    else if (eq(op, ".globl") || eq(op, ".global") || eq(op, ".extern")) {
        if (rt_strlen(arg) >= COMPILER_IR_NAME_CAPACITY) return -1;
        int index = object_writer_get_symbol(a, arg);
        if (index < 0) return -1;
        a->symbols[index].global = 1;
    } else if (eq(op, ".p2align") || eq(op, ".balign")) {
        ObjectSection sec = a->current_section;
        size_t n = sec == OBJECT_SECTION_TEXT ? a->text_size : sec == OBJECT_SECTION_DATA ? a->data_size : a->bss_size;
        if (!sec || number(arg, &value)) return -1;
        if (eq(op, ".balign")) {
            if (!value || value > 16 || (value & (value - 1))) return -1;
            unsigned int power = 0;
            while ((1U << power) < value) ++power;
            value = power;
        }
        if (value > 4) return -1;
        ObjectFragment *f = &a->fragments[a->active[sec]];
        if (f->align < (1U << value)) f->align = 1U << value;
        n -= f->start;
        if (value > obj->alignment[sec]) obj->alignment[sec] = (unsigned int)value;
        return pad(obj, (0U - n) & ((1U << value) - 1U));
    } else if (eq(op, ".zero")) {
        if (number(arg, &value)) return -1;
        return pad(obj, value);
    } else {
        size_t width = eq(op, ".byte") ? 1 : eq(op, ".short") ? 2 : eq(op, ".long") ? 4 : eq(op, ".quad") ? 8 : 0;
        if (!width || a->current_section != OBJECT_SECTION_DATA || width > sizeof(a->data) - a->data_size) return -1;
        if (number(arg, &value)) {
            int64_t addend;
            if (width != 8 || object_writer_split_addend(arg, &addend) ||
                relocation(obj, arg, ARM_ABS64, MACH_ABS)) return -1;
            /* Mach-O stores the addend in the data; ELF uses RELA. */
            value = obj->darwin ? (uint64_t)addend : 0;
            if (!obj->darwin) a->relocs[a->reloc_count - 1].addend = addend;
        }
        for (size_t i = 0; i < width; ++i) a->data[a->data_size++] = (unsigned char)(value >> (8 * i));
    }
    return 0;
}

static int memory_op(ArmObject *obj, const char *op, unsigned int rt, unsigned int rn,
                     int wide, char *offset, const char *shift, const char *amount) {
    int access;
    if (eq(op, "ldr") || eq(op, "str")) access = wide ? 8 : 4;
    else if (eq(op, "ldrsw")) access = -4;
    else if (eq(op, "ldrb") || eq(op, "strb")) access = 1;
    else if (eq(op, "ldrsb")) access = -1;
    else if (eq(op, "ldrh") || eq(op, "strh")) access = 2;
    else if (eq(op, "ldrsh")) access = -2;
    else return -1;
    unsigned opcode = arm_memory_opcode(op[0] == 's', access);
    unsigned scale = opcode >> 30;
    uint64_t imm = 0;
    int index = reg(offset);
    if (index >= 0) {
        if (*offset != 'x' || index == 31) return -1;
        if (*shift && (!eq(shift, "lsl") || number(amount, &imm) || imm != scale)) return -1;
        /* Register offset, UXTX, optional scaling by the access size. */
        opcode = (opcode & ~0x01000000U) | 0x00206800U | (*shift ? 0x1000U : 0);
        return word(obj->a, opcode | (unsigned int)index << 16 | rn << 5 | rt);
    }
    if (*offset && *offset != '#') {
        static const unsigned int kinds[] = {ARM_BYTE, ARM_HALF, ARM_WORD, ARM_DOUBLE};
        if (relocation(obj, offset, kinds[scale], MACH_PAGEOFF)) return -1;
    } else if (*offset && number(offset, &imm)) return -1;
    if ((imm & ((1U << scale) - 1)) || (imm >> scale) > 4095) return -1;
    return word(obj->a, opcode | (unsigned int)(imm >> scale) << 10 | rn << 5 | rt);
}

static int vector_reg(const char *text, char prefix, const char *shape) {
    if (text[0] != prefix || text[1] < '0' || text[1] > '9') return -1;
    int number = text[1] - '0';
    text += 2;
    if (*text >= '0' && *text <= '9') number = number * 10 + (*text++ - '0');
    return number < 32 && eq(text, shape) ? number : -1;
}

static int vector_operand(const char *text, const char *shape) {
    return *shape == '.' ? vector_reg(text, 'v', shape) : vector_reg(text, *shape, "");
}

static int vector_range(const char *text, int length) {
    char range[32];
    size_t len = rt_strlen(text);
    if (len < 2 || len >= sizeof(range) || text[0] != '{' || text[len-1] != '}') return -1;
    rt_copy_string(range, sizeof(range), text);
    range[len-1] = 0;
    size_t split = rt_find_byte(range, len, '-');
    if (split >= len) return -1;
    range[split] = 0;
    int first = vector_reg(range+1, 'v', ".16b");
    int last = vector_reg(range+split+1, 'v', ".16b");
    return first >= 0 && last == first + length - 1 ? first : -1;
}

static int neon(ObjectAssembler *a, char **v, int count) {
    const char *op = v[0];
    int d, n, m;
    if (eq(op, "ldr") || eq(op, "str")) {
        uint64_t offset = 0;
        d = vector_reg(v[1], 'q', "");
        n = reg(v[2]);
        if (d < 0 || n < 0 || (v[2][0] != 'x' && !eq(v[2], "sp")) ||
            (count != 3 && (count != 4 || number(v[3], &offset))) ||
            offset % 16 || offset / 16 > 4095) return -1;
        return word(a, arm_encode_vector(eq(op, "ldr") ? V_LDR : V_STR, d, n, (unsigned)offset));
    }
    for (int k = 0; k < V_COUNT; ++k) {
        const ArmVectorForm *form = &arm_vector_forms[k];
        if (!eq(form->name, op)) continue;
        int multi = k >= V_LD3 && k <= V_ST4;
        int table = k >= V_TBL2 && k <= V_TBX4;
        d = multi ? vector_range(v[1], k == V_LD3 || k == V_ST3 ? 3 : 4) : vector_operand(v[1], form->dst);
        if (d < 0) continue;
        if (k == V_MOVI) {
            if (count == 3 && eq(v[2], "#0")) return word(a, arm_encode_vector(V_MOVI, d, 0, 0));
            return -1;
        }
        n = table ? vector_range(v[2], k == V_TBL2 ? 2 : 4) : vector_operand(v[2], form->src);
        if (n < 0) continue;
        unsigned arg = 0;
        if (k <= V_MLS || (k >= V_AND && k <= V_ADD_D) || table || k == V_EXT) {
            m = vector_operand(v[3], form->src);
            if (count != (k == V_EXT ? 5 : 4) || m < 0) return -1;
            arg = (unsigned)m;
            if (k == V_EXT) {
                uint64_t lane;
                if (number(v[4], &lane) || lane >= 16) return -1;
                arg |= (unsigned)lane << 5;
            }
        } else if (k == V_LDUR || k == V_STUR) {
            uint64_t offset;
            if (count != 4 || number(v[3], &offset) || offset + 256 > 511) return -1;
            arg = (unsigned)offset;
        } else if (k == V_USHR || k == V_USHR_B || k == V_SHRN || k == V_SLI || k == V_LANE) {
            uint64_t imm;
            if (count != 4 || number(v[3], &imm)) return -1;
            if ((k == V_SHRN && (!imm || imm > 8)) || (k == V_SLI && imm >= 8) || (k == V_LANE && imm >= 16) ||
                (k == V_USHR && (!imm || imm > 32)) || (k == V_USHR_B && (!imm || imm > 8))) return -1;
            arg = (unsigned)imm;
        } else if (count != 3) return -1;
        return word(a, arm_encode_vector(k, d, n, arg));
    }
    return -1;
}

static int instruction(ArmObject *obj, char **v, int count, int pre, int post) {
    ObjectAssembler *a = obj->a;
    const char *op = v[0];
    uint64_t imm = 0;
    if ((eq(op, "ldp") || eq(op, "stp")) && v[1][0] == 'q') {
        int first = vector_reg(v[1], 'q', ""), second = vector_reg(v[2], 'q', ""), base = reg(v[3]);
        if (first < 0 || second < 0 || base < 0 || (v[3][0] != 'x' && !eq(v[3], "sp")) ||
            (count != 4 && count != 5) || (count == 5 && number(v[4], &imm)) ||
            imm % 16 || imm + 1024 > 2032) return -1;
        ArmAddressMode mode = pre ? A64_PRE_INDEX : post ? A64_POST_INDEX : A64_OFFSET;
        return word(a, arm_encode_pair(op[0] == 's', first, second, base, (int)imm, mode, 1));
    }
    if ((count >= 3 && (v[1][0] == 'v' || v[1][0] == 'q' || v[1][0] == '{')) ||
        eq(op, "addv") || eq(op, "addp") || eq(op, "umaxv") || eq(op, "uaddlv") ||
        eq(op, "umov") || eq(op, "clz") || eq(op, "rbit") || eq(op, "rev") ||
        (eq(op, "fmov") && v[2][0] == 's'))
        return pre || post ? -1 : neon(a, v, count);
    if (eq(op, "svc") && count == 2 && !number(v[1], &imm) && imm < 65536)
        return word(a, 0xd4000001U | (unsigned int)imm << 5);
    if (eq(op, "ret")) return word(a, 0xd65f03c0U);
    if (eq(op, "yield") && count == 1) return word(a, 0xd503203fU);
    if (eq(op, "clrex")) return word(a, 0xd5033f5fU);
    if (eq(op, "dmb") && eq(v[1], "ish")) return word(a, 0xd5033bbfU);
    if (eq(op, "b")) return branch(obj, v[1], 26, 0x14000000U);
    if (op[0] == 'b' && op[1] == '.') {
        int cond = arm_condition(op + 2);
        return cond < 0 ? -1 : branch(obj, v[1], 19, 0x54000000U | (unsigned int)cond);
    }
    if (eq(op, "bl")) {
        if (relocation(obj, v[1], ARM_CALL, MACH_CALL)) return -1;
        return word(a, 0x94000000U);
    }
    int rd = reg(v[1]), rn = reg(v[2]), rm = reg(v[3]);
    if (rd < 0) return -1;
    unsigned int d = (unsigned int)rd;
    int wide = v[1][0] == 'x' || eq(v[1], "sp");
    unsigned int sf = wide ? 0x80000000U : 0;
    if (eq(op, "adrp")) {
        if (relocation(obj, v[2], ARM_PAGE, MACH_PAGE)) return -1;
        return word(a, 0x90000000U | d);
    }
    if (eq(op, "blr")) return word(a, 0xd63f0000U | d << 5);
    if (eq(op, "cbnz") || eq(op, "cbz"))
        return branch(obj, v[2], 19, sf | (eq(op, "cbnz") ? 0x35000000U : 0x34000000U) | d);
    if (eq(op, "cset")) {
        int cond = arm_condition(v[2]);
        if (cond < 0) return -1;
        return word(a, arm_encode_regs(A64_CSET, wide, d, 0, 0, cond));
    }
    if (v[2][0] == '#') {
        if (number(v[2], &imm)) return -1;
        if (eq(op, "cmp")) {
            unsigned code = arm_encode_immediate(A64_CMP, wide, d, 0, imm);
            return code ? word(a, code) : -1;
        }
        if (!eq(op, "mov") && !eq(op, "movz") && !eq(op, "movk") && !eq(op, "movn")) return -1;
        uint64_t shift = 0;
        if (count > 3 && (!eq(v[3], "lsl") || number(v[4], &shift))) return -1;
        if (imm > 65535 || shift % 16 || shift >= (wide ? 64U : 32U)) return -1;
        return word(a, sf | (eq(op, "movk") ? 0x72800000U : eq(op, "movn") ? 0x12800000U : 0x52800000U) |
                       (unsigned int)(shift / 16) << 21 | (unsigned int)imm << 5 | d);
    }
    if (rn < 0) return -1;
    unsigned int n = (unsigned int)rn, dn = d | n << 5;
    if (eq(op, "cinc")) {
        int cond = arm_condition(v[3]);
        if (cond < 0) return -1;
        return word(a, arm_encode_regs(A64_CINC, wide, d, n, 0, cond));
    }
    if (eq(op, "mov")) return word(a, sf | ((eq(v[1], "sp") || eq(v[2], "sp")) ?
                                          0x11000000U | dn : 0x2a0003e0U | n << 16 | d));
    if (eq(op, "cmp")) return word(a, arm_encode_regs(A64_CMP, wide, d, n, 0, 0));
    if (eq(op, "neg") || eq(op, "negs") || eq(op, "ngc") || eq(op, "mvn")) {
        unsigned int code = eq(op, "neg") ? 0x4b0003e0U : eq(op, "negs") ? 0x6b0003e0U :
                            eq(op, "ngc") ? 0x5a0003e0U : 0x2a2003e0U;
        return word(a, sf | code | n << 16 | d);
    }
    if (eq(op, "fmov")) return word(a, (wide ? 0x9e660000U : 0x9e670000U) | dn);
    if (eq(op, "fcmp")) return word(a, 0x1e602000U | d << 5 | n << 16);
    if (eq(op, "scvtf")) return word(a, 0x9e620000U | dn);
    if (eq(op, "ucvtf")) return word(a, 0x9e630000U | dn);
    if (eq(op, "fcvtzs")) return word(a, 0x9e780000U | dn);
    if (eq(op, "fcvtzu")) return word(a, 0x9e790000U | dn);
    if ((op[0] == 's' || op[0] == 'u') && op[1] == 'x' && op[2] == 't') {
        ArmOp code = op[0] == 's' ? (op[3] == 'b' ? A64_SXTB : op[3] == 'h' ? A64_SXTH : A64_SXTW) :
                                    (op[3] == 'b' ? A64_UXTB : op[3] == 'h' ? A64_UXTH : A64_UXTW);
        return word(a, arm_encode_regs(code, wide, d, n, 0, 0));
    }
    if (eq(op, "stp") || eq(op, "ldp")) {
        if (rm < 0 || (count > 4 && number(v[4], &imm)) || imm % 8 || imm + 512 > 1016) return -1;
        ArmAddressMode mode = pre ? A64_PRE_INDEX : post ? A64_POST_INDEX : A64_OFFSET;
        return word(a, arm_encode_pair(op[0] == 's', d, n, rm, (int)imm, mode, 0));
    }
    if (!rt_strncmp(op, "ldar", 4) || !rt_strncmp(op, "stlr", 4) ||
        !rt_strncmp(op, "ldaxr", 5) || !rt_strncmp(op, "stlxr", 5)) {
        char suffix = op[rt_strlen(op) - 1];
        int exclusive = op[3] == 'x';
        int store = op[0] == 's';
        int x = exclusive && store ? v[2][0] == 'x' : wide;
        unsigned int size = suffix == 'b' ? 0 : suffix == 'h' ? 1 : x ? 3 : 2;
        unsigned int code = size << 30 | (exclusive ? 0x0800fc00U : 0x0880fc00U);
        if (exclusive && store) return rm < 0 ? -1 : word(a, code | d << 16 | (unsigned int)rm << 5 | n);
        return word(a, code | (store ? 0x1f0000U : 0x5f0000U) | dn);
    }
    if (!rt_strncmp(op, "ldur", 4) || !rt_strncmp(op, "stur", 4) ||
        ((pre || post) && (!rt_strncmp(op, "str", 3) || !rt_strncmp(op, "ldr", 3)))) {
        const char *suffix = op + (op[2] == 'u' ? 4 : 3);
        int access = eq(suffix, "sw") ? -4 : eq(suffix, "sh") ? -2 : eq(suffix, "sb") ? -1 :
                     eq(suffix, "h") ? 2 : eq(suffix, "b") ? 1 : !*suffix ? (wide ? 8 : 4) : 0;
        if (!access || count != 4 || number(v[3], &imm) || imm + 256 > 511 ||
            (access < 0 && (!wide || op[0] == 's')) || (access > 0 && access < 4 && wide) ||
            ((pre || post) && (op[2] == 'u' || (d == n && n != ARM_SP)))) return -1;
        ArmAddressMode mode = pre ? A64_PRE_INDEX : post ? A64_POST_INDEX : A64_OFFSET;
        return word(a, arm_encode_unscaled(op[0] == 's', access, d, n, (int)imm, mode));
    }
    if ((op[0] == 'l' && op[1] == 'd') || (op[0] == 's' && op[1] == 't'))
        return memory_op(obj, op, d, n, wide, v[3], v[4], v[5]);
    if (rm < 0) {
        if (v[3][0] != '#') {
            if (!eq(op, "add") || !*v[3] || relocation(obj, v[3], ARM_PAGEOFF, MACH_PAGEOFF)) return -1;
        } else if (number(v[3], &imm)) return -1;
        if (eq(op, "ror")) {
            if (imm >= (wide ? 64U : 32U)) return -1;
            return word(a, (wide ? 0x93c00000U : 0x13800000U) | n << 16 | (unsigned int)imm << 10 | dn);
        }
        int kind = eq(op, "add") ? A64_ADD : eq(op, "sub") ? A64_SUB : arm_binary_opcode(op);
        if (kind < 0) return -1;
        unsigned code = arm_encode_immediate(kind, wide, d, n, imm);
        return code ? word(a, code) : -1;
    }
    unsigned int regs = dn | (unsigned int)rm << 16;
    if (eq(op, "umull") || eq(op, "smull") || eq(op, "smulh")) {
        int high = eq(op, "smulh");
        if (!wide || count != 4 || v[2][0] != (high ? 'x' : 'w') || v[3][0] != v[2][0]) return -1;
        return word(a, arm_encode_regs(high ? A64_SMULH : op[0] == 's' ? A64_SMULL : A64_UMULL, wide, d, n, rm, 0));
    }
    if (eq(op, "add") || eq(op, "sub")) {
        unsigned int ext = (eq(v[1], "sp") || eq(v[2], "sp")) ? 0x206000U : 0;
        if (count > 4) {
            if (!eq(v[4], "lsl") || number(v[5], &imm) || imm >= (ext ? 5U : wide ? 64U : 32U)) return -1;
            regs |= (unsigned int)imm << 10;
        }
        return word(a, sf | (op[0] == 's' ? 0x4b000000U : 0x0b000000U) | ext | regs);
    }
    if (eq(op, "madd") || eq(op, "msub")) {
        int ra = reg(v[4]);
        return ra < 0 ? -1 : word(a, arm_encode_regs(op[1] == 's' ? A64_MSUB : A64_MADD, wide, d, n, rm, ra));
    }
    if (eq(op, "orr") && count > 4) {
        if (!eq(v[4], "lsl") || number(v[5], &imm) || imm >= (wide ? 64U : 32U)) return -1;
    }
    int kind = arm_binary_opcode(op);
    if (kind >= 0) return word(a, arm_encode_regs(kind, wide, d, n, rm, (unsigned)imm));
    static const struct { char name[8]; unsigned int bits; } operations[] = {
        {"adds",0x2b000000U}, {"subs",0x6b000000U}, {"adc",0x1a000000U},
        {"sbc",0x5a000000U}, {"sbcs",0x7a000000U},
        {"fadd",0x1e602800U}, {"fsub",0x1e603800U}, {"fmul",0x1e600800U}, {"fdiv",0x1e601800U}
    };
    for (size_t i = 0; i < sizeof(operations)/sizeof(operations[0]); ++i)
        if (eq(op, operations[i].name)) return word(a, sf | operations[i].bits | regs);
    return -1;
}

static int arm_line(void *context, const char *line) {
    ArmObject *obj = context;
    ObjectAssembler *a = obj->a;
    char text[256];
    char *v[6];
    int count = 0, pre = 0, post = 0;
    int status = -1;
    while (*line == ' ' || *line == '\t') ++line;
    size_t len = rt_strlen(line);
    if (!len) return 0;
    if (len >= sizeof(text)) goto fail;
    memcpy(text, line, len + 1);
    if (text[len-1] == ':') {
        text[len-1] = '\0';
        status = define_label(obj, text);
    } else {
        int start = 1;
        for (char *p = text; *p; ++p) {
            if (*p == ']') post = p[1] == ',';
            if (*p == '!') pre = 1;
            if (*p == ',' || *p == ' ' || *p == '[' || *p == ']' || *p == '!') {
                *p = '\0';
                start = 1;
            } else if (start) {
                if (count == 6) goto fail;
                v[count++] = p;
                start = 0;
            }
        }
        for (int i = count; i < 6; ++i) v[i] = text + len;
        if (*v[0] == '.') status = directive(obj, v[0], v[1]);
        else if (obj->read_instructions && a->current_section == OBJECT_SECTION_TEXT)
            status = instruction(obj, v, count, pre, post);
    }
    if (status == 0) return 0;
fail:
    if (!a->writer->error_message[0]) {
        char message[COMPILER_ERROR_CAPACITY] = "cannot encode AArch64: ";
        rt_copy_string(message + rt_strlen(message), sizeof(message) - rt_strlen(message), line);
        object_writer_set_error(a->writer, message);
    }
    return -1;
}

static size_t aligned(size_t n, unsigned int shift) {
    size_t mask = ((size_t)1 << shift) - 1;
    return (n + mask) & ~mask;
}

/* Literals are the final bytes of the data buffer, but belong in __TEXT.
   Keep zero-fill last and translate the internal section IDs at output. */
static int write_macho(ArmObject *obj, int fd) {
    ObjectAssembler *a = obj->a;
    unsigned sections = obj->literals ? 4 : 3;
    size_t SEGMENT = 32, BUILD = SEGMENT + 72 + sections * 80, SYMTAB = BUILD + 24;
    size_t DYSYMTAB = SYMTAB + 24, CONTENT = DYSYMTAB + 80 + 8;
    const char names[][8] = {"", "__text", "__data", "__bss", "__const"};
    size_t writable = obj->literals ? obj->literal_start : a->data_size;
    size_t sizes[] = {0, a->text_size, writable, a->bss_size, a->data_size - writable};
    size_t addresses[4] = {0};
    addresses[2] = aligned(a->text_size, obj->alignment[2]);
    size_t file_bytes = addresses[2] + a->data_size;
    addresses[3] = aligned(file_bytes, obj->alignment[3]);
    size_t reloc = aligned(CONTENT + file_bytes, 3);
    size_t symbols = reloc + 8 * a->reloc_count;
    size_t strings = symbols + 16 * a->symbol_count;
    size_t end = strings + 1;
    for (size_t i = 0; i < a->symbol_count; ++i) end += rt_strlen(a->symbols[i].name) + 1;
    end = aligned(end, 3);
    unsigned char *file = rt_malloc(end);
    if (!file) return -1;
    rt_memset(file, 0, end);
    tool_store_u32_le(file, 0xfeedfacfU);
    tool_store_u32_le(file + 4, 0x0100000cU);
    tool_store_u32_le(file + 12, 1);
    tool_store_u32_le(file + 16, 4);
    tool_store_u32_le(file + 20, DYSYMTAB + 80 - SEGMENT);
    if (obj->subsections) tool_store_u32_le(file + 24, 0x2000);
    unsigned char *seg = file + SEGMENT;
    tool_store_u32_le(seg, 0x19);
    tool_store_u32_le(seg + 4, BUILD - SEGMENT);
    tool_store_u64_le(seg + 32, addresses[3] + a->bss_size);
    tool_store_u64_le(seg + 40, CONTENT);
    tool_store_u64_le(seg + 48, file_bytes);
    tool_store_u32_le(seg + 56, 7);
    tool_store_u32_le(seg + 60, 7);
    tool_store_u32_le(seg + 64, sections);
    tool_store_u32_le(file + BUILD, 0x32);
    tool_store_u32_le(file + BUILD + 4, 24);
    tool_store_u32_le(file + BUILD + 8, 1);
    tool_store_u32_le(file + BUILD + 12, 11U << 16);
    tool_store_u32_le(file + SYMTAB, 2);
    tool_store_u32_le(file + SYMTAB + 4, 24);
    tool_store_u32_le(file + SYMTAB + 8, (uint32_t)symbols);
    tool_store_u32_le(file + SYMTAB + 12, (uint32_t)a->symbol_count);
    tool_store_u32_le(file + SYMTAB + 16, (uint32_t)strings);
    tool_store_u32_le(file + SYMTAB + 20, (uint32_t)(end - strings));
    tool_store_u32_le(file + DYSYMTAB, 0xb);
    tool_store_u32_le(file + DYSYMTAB + 4, 80);
    unsigned int index = 0, str = 1;
    for (int group = 0; group < 3; ++group) {
        unsigned int first = index;
        for (size_t i = 0; i < a->symbol_count; ++i) {
            ObjectSymbol *s = &a->symbols[i];
            if ((s->defined ? s->global : 2) != group) continue;
            unsigned char *entry = file + symbols + 16 * index;
            s->sym_index = index++;
            tool_store_u32_le(entry, str);
            size_t length = rt_strlen(s->name) + 1;
            memcpy(file + strings + str, s->name, length);
            str += (unsigned int)length;
            entry[4] = (unsigned char)((s->defined ? 0xe : 0) | s->global);
            entry[5] = (unsigned char)(s->section == OBJECT_SECTION_BSS ? sections :
                       s->section == OBJECT_SECTION_DATA && obj->literals && s->offset >= writable ? 3 : s->section);
            tool_store_u64_le(entry + 8, addresses[s->section] + s->offset);
        }
        tool_store_u32_le(file + DYSYMTAB + 8 + group * 8, first);
        tool_store_u32_le(file + DYSYMTAB + 12 + group * 8, index - first);
    }
    for (unsigned int ordinal = 1; ordinal <= sections; ++ordinal) {
        unsigned sec = ordinal < 3 ? ordinal : ordinal == sections ? 3 : 4;
        unsigned char *h = seg + 72 + (ordinal - 1) * 80;
        size_t address = sec == 4 ? addresses[2] + writable : addresses[sec];
        rt_copy_string((char *)h, 16, names[sec]);
        rt_copy_string((char *)h + 16, 16, sec == 1 || sec == 4 ? "__TEXT" : "__DATA");
        tool_store_u64_le(h + 32, address);
        tool_store_u64_le(h + 40, sizes[sec]);
        if (sec != 3) tool_store_u32_le(h + 48, (uint32_t)(CONTENT + address));
        tool_store_u32_le(h + 52, sec == 4 ? 0 : obj->alignment[sec]);
        tool_store_u32_le(h + 64, sec == 1 ? 0x80000400U : sec == 3 ? 1 : 0);
        size_t start = reloc;
        for (size_t i = a->reloc_count; i; --i) {
            const ObjectRelocation *r = &a->relocs[i-1];
            int literal = r->section == OBJECT_SECTION_DATA && r->offset >= writable;
            if ((literal ? 4U : (unsigned)r->section) != sec) continue;
            int sym = object_writer_find_symbol(a, r->name);
            if (sym < 0) { rt_free(file); return -1; }
            uint32_t info = a->symbols[sym].sym_index | (1U << 27) | (r->type << 28);
            info |= (r->type == MACH_ABS ? 3U : 2U) << 25;
            if (r->type == MACH_CALL || r->type == MACH_PAGE || r->type == MACH_GOT) info |= 1U << 24;
            tool_store_u32_le(file + reloc, (uint32_t)(literal ? r->offset - writable : r->offset));
            tool_store_u32_le(file + reloc + 4, info);
            reloc += 8;
        }
        if (reloc > start) {
            tool_store_u32_le(h + 56, (uint32_t)start);
            tool_store_u32_le(h + 60, (uint32_t)((reloc - start) / 8));
        }
    }
    memcpy(file + CONTENT, a->text, a->text_size);
    memcpy(file + CONTENT + addresses[2], a->data, a->data_size);
    int status = rt_write_all(fd, file, end);
    rt_free(file);
    return status;
}

static int build_arm64(CompilerObjectWriter *writer, CompilerTarget target, const CompilerIr *ir,
                       const CompilerSource *source, int fd, int function_sections, int data_sections) {
    CompilerBackend backend;
    ArmObject obj = {0};
    ObjectAssembler *a = object_writer_begin(writer);
    obj.a = a;
    obj.darwin = compiler_target_is_darwin(target);
    obj.read_instructions = source != 0 || !obj.darwin;
    compiler_backend_init(&backend, target, function_sections, data_sections);
    backend.object_line = arm_line;
    backend.arm_word = arm_word;
    backend.object_context = &obj;
    if (source) {
        if (object_writer_section(a, ".text", OBJECT_SECTION_TEXT) || object_writer_lines(source, arm_line, &obj)) {
            if (!writer->error_message[0]) object_writer_set_error(writer, "invalid ARM64 assembly input");
            return -1;
        }
    } else if (compiler_backend_emit_assembly(&backend, ir, -1)) {
        if (!writer->error_message[0]) object_writer_set_error(writer, compiler_backend_error_message(&backend));
        return -1;
    }
    if (fix_branches(&obj)) {
        object_writer_set_error(writer, "undefined or out-of-range AArch64 branch");
        return -1;
    }
    for (size_t i = 0; i < a->symbol_count; ++i)
        if (!a->symbols[i].defined) a->symbols[i].global = 1;
    int rc = obj.darwin ? write_macho(&obj, fd) : object_writer_build_elf(a, fd, EM_AARCH64);
    if (rc && !writer->error_message[0]) object_writer_set_error(writer, "failed to write AArch64 object");
    return rc;
}

int object_writer_arm64(CompilerObjectWriter *writer, CompilerTarget target, const CompilerIr *ir,
                        int fd, int function_sections, int data_sections) {
    return build_arm64(writer, target, ir, 0, fd, function_sections, data_sections);
}

int object_writer_assemble_arm64(CompilerObjectWriter *writer, CompilerTarget target, const CompilerSource *source, int fd) {
    return build_arm64(writer, target, 0, source, fd, 0, 0);
}
