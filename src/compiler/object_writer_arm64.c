/* Encode the backend's A64 instruction stream, not arbitrary assembler input. */
#include "object_writer_internal.h"
#include "tool_util.h"

enum {
    ARM_ABS64 = 257, ARM_PAGE = 275, ARM_PAGEOFF = 277, ARM_BYTE = 278,
    ARM_CALL = 283, ARM_HALF = 284, ARM_WORD = 285, ARM_DOUBLE = 286
};
enum { MACH_ABS = 0, MACH_CALL = 2, MACH_PAGE = 3, MACH_PAGEOFF = 4, MACH_GOT = 5, MACH_GOTOFF = 6 };

typedef struct {
    ObjectAssembler *a;
    int darwin;
    int subsections;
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

static int condition(const char *s) {
    static const char names[][3] = {"eq","ne","hs","lo","mi","pl","vs","vc","hi","ls","ge","lt","gt","le"};
    for (int i = 0; i < 14; ++i) if (eq(s, names[i])) return i;
    return -1;
}

static int word(ObjectAssembler *a, uint32_t instruction) {
    if (a->text_size > sizeof(a->text) - 4) return -1;
    tool_store_u32_le(a->text + a->text_size, instruction);
    a->text_size += 4;
    return 0;
}

static int relocation(ArmObject *obj, char *name, unsigned int elf, unsigned int mach) {
    ObjectAssembler *a = obj->a;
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
    if (!*name || rt_strlen(name) >= COMPILER_IR_NAME_CAPACITY) return -1;
    int index = object_writer_get_symbol(a, name);
    if (index < 0) return -1;
    if (elf == ARM_CALL) a->symbols[index].is_function = 1;
    return object_writer_add_relocation(a, a->current_section, name,
        a->current_section == OBJECT_SECTION_TEXT ? a->text_size : a->data_size, obj->darwin ? mach : elf, 0);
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
    else if (eq(op, ".data")) return object_writer_section(a, op, OBJECT_SECTION_DATA);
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

/* The backend emits contiguous (possibly rotated) full-register masks. */
static int logical_mask(uint64_t mask, unsigned int width, unsigned int *fields) {
    uint64_t full = width == 64 ? ~0ULL : 0xffffffffULL;
    if (!mask || mask >= full) return -1;
    for (unsigned int shift = 0; shift < width; ++shift) {
        if (!(mask & (mask + 1))) {
            unsigned int ones = 0;
            while (mask) { ++ones; mask >>= 1; }
            *fields = (width == 64 ? 1U << 22 : 0) | (((width - shift) % width) << 16) | ((ones - 1) << 10);
            return 0;
        }
        mask = (mask >> 1) | ((mask & 1) << (width - 1));
    }
    return -1;
}

static int memory_op(ArmObject *obj, const char *op, unsigned int rt, unsigned int rn,
                     int wide, char *offset, const char *shift, const char *amount) {
    unsigned int scale = wide ? 3 : 2;
    unsigned int opcode;
    if (eq(op, "ldr")) opcode = wide ? 0xf9400000U : 0xb9400000U;
    else if (eq(op, "str")) opcode = wide ? 0xf9000000U : 0xb9000000U;
    else if (eq(op, "ldrsw")) { opcode = 0xb9800000U; scale = 2; }
    else if (eq(op, "ldrb")) { opcode = 0x39400000U; scale = 0; }
    else if (eq(op, "ldrsb")) { opcode = 0x39800000U; scale = 0; }
    else if (eq(op, "strb")) { opcode = 0x39000000U; scale = 0; }
    else if (eq(op, "ldrh")) { opcode = 0x79400000U; scale = 1; }
    else if (eq(op, "ldrsh")) { opcode = 0x79800000U; scale = 1; }
    else if (eq(op, "strh")) { opcode = 0x79000000U; scale = 1; }
    else if (eq(op, "stur") || eq(op, "ldur")) {
        uint64_t imm;
        if (number(offset, &imm) || imm + 256 > 511) return -1;
        opcode = (wide ? 0xf8000000U : 0xb8000000U) | (op[0] == 'l' ? 1U << 22 : 0);
        return word(obj->a, opcode | ((unsigned int)imm & 511) << 12 | rn << 5 | rt);
    } else return -1;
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

static int neon(ObjectAssembler *a, char **v, int count) {
    const char *op = v[0];
    int d, n, m;
    if (eq(op, "umull") || eq(op, "umull2")) {
        int high = eq(op, "umull2");
        d = vector_reg(v[1], 'v', ".2d");
        n = vector_reg(v[2], 'v', high ? ".4s" : ".2s");
        m = vector_reg(v[3], 'v', high ? ".4s" : ".2s");
        if (count != 4 || d < 0 || n < 0 || m < 0) return -1;
        return word(a, (high ? 0x6ea0c000U : 0x2ea0c000U) |
                       (unsigned int)m << 16 | (unsigned int)n << 5 | (unsigned int)d);
    }
    if (eq(op, "ldr") || eq(op, "str")) {
        uint64_t offset = 0;
        d = vector_reg(v[1], 'q', "");
        n = reg(v[2]);
        if (d < 0 || n < 0 || (v[2][0] != 'x' && !eq(v[2], "sp")) ||
            (count != 3 && (count != 4 || number(v[3], &offset))) ||
            offset % 16 || offset / 16 > 4095) return -1;
        return word(a, (eq(op, "ldr") ? 0x3dc00000U : 0x3d800000U) |
                       (unsigned int)(offset / 16) << 10 | (unsigned int)n << 5 | (unsigned int)d);
    }
    if (eq(op, "fmov")) {
        d = reg(v[1]);
        n = vector_reg(v[2], 's', "");
        if (count != 3 || d < 0 || v[1][0] != 'w' || n < 0) return -1;
        return word(a, 0x1e260000U | (unsigned int)n << 5 | (unsigned int)d);
    }
    if (eq(op, "addv")) {
        d = vector_reg(v[1], 's', "");
        n = vector_reg(v[2], 'v', ".4s");
        if (count != 3 || d < 0 || n < 0) return -1;
        return word(a, 0x4eb1b800U | (unsigned int)n << 5 | (unsigned int)d);
    }
    int bytes = vector_reg(v[1], 'v', ".16b") >= 0;
    const char *shape = bytes ? ".16b" : ".4s";
    d = vector_reg(v[1], 'v', eq(op, "uaddlp") ? ".8h" : shape);
    if (d < 0) return -1;
    if (eq(op, "movi") && !bytes && count == 3 && eq(v[2], "#0"))
        return word(a, 0x4f000400U | (unsigned int)d);
    if (eq(op, "dup")) {
        n = reg(v[2]);
        if (count != 3 || n < 0 || v[2][0] != 'w') return -1;
        return word(a, (bytes ? 0x4e010c00U : 0x4e040c00U) | (unsigned int)n << 5 | (unsigned int)d);
    }
    n = vector_reg(v[2], 'v', eq(op, "uaddlp") ? ".16b" : eq(op, "uadalp") ? ".8h" : shape);
    if (n < 0) return -1;
    unsigned int fields = (unsigned int)n << 5 | (unsigned int)d;
    if (eq(op, "uaddlp") && count == 3) return word(a, 0x6e202800U | fields);
    if (eq(op, "uadalp") && !bytes && count == 3) return word(a, 0x6e606800U | fields);
    if (count != 4) return -1;
    if (eq(op, "ushr") && bytes && eq(v[3], "#7")) return word(a, 0x6f090400U | fields);
    if (eq(op, "ushr") && !bytes) {
        uint64_t shift;
        if (number(v[3], &shift) || !shift || shift > 32) return -1;
        return word(a, 0x6f000400U | (64U - (unsigned int)shift) << 16 | fields);
    }
    m = vector_reg(v[3], 'v', shape);
    if (m < 0) return -1;
    fields |= (unsigned int)m << 16;
    if (eq(op, "cmeq")) return word(a, (bytes ? 0x6e208c00U : 0x6ea08c00U) | fields);
    if (eq(op, "cmhi")) return word(a, (bytes ? 0x6e203400U : 0x6ea03400U) | fields);
    if (eq(op, "eor") && bytes) return word(a, 0x6e201c00U | fields);
    if (eq(op, "add") && !bytes) return word(a, 0x4ea08400U | fields);
    if (eq(op, "sub") && !bytes) return word(a, 0x6ea08400U | fields);
    if (eq(op, "uzp2") && !bytes) return word(a, 0x4e805800U | fields);
    if (eq(op, "mls") && !bytes) return word(a, 0x6ea09400U | fields);
    return -1;
}

static int instruction(ArmObject *obj, char **v, int count, int pre, int post) {
    ObjectAssembler *a = obj->a;
    const char *op = v[0];
    uint64_t imm = 0;
    if ((count >= 3 && (v[1][0] == 'v' || v[1][0] == 'q')) || eq(op, "addv") ||
        (eq(op, "fmov") && v[2][0] == 's'))
        return pre || post ? -1 : neon(a, v, count);
    if (eq(op, "svc") && count == 2 && !number(v[1], &imm) && imm < 65536)
        return word(a, 0xd4000001U | (unsigned int)imm << 5);
    if (eq(op, "ret")) return word(a, 0xd65f03c0U);
    if (eq(op, "clrex")) return word(a, 0xd5033f5fU);
    if (eq(op, "dmb") && eq(v[1], "ish")) return word(a, 0xd5033bbfU);
    if (eq(op, "b")) return branch(obj, v[1], 26, 0x14000000U);
    if (op[0] == 'b' && op[1] == '.') {
        int cond = condition(op + 2);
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
        int cond = condition(v[2]);
        if (cond < 0) return -1;
        return word(a, sf | 0x1a9f07e0U | (unsigned int)(cond ^ 1) << 12 | d);
    }
    if (v[2][0] == '#') {
        if (number(v[2], &imm)) return -1;
        if (eq(op, "cmp"))
            return imm > 4095 ? -1 : word(a, sf | 0x7100001fU | (unsigned int)imm << 10 | d << 5);
        if (!eq(op, "mov") && !eq(op, "movz") && !eq(op, "movk")) return -1;
        uint64_t shift = 0;
        if (count > 3 && (!eq(v[3], "lsl") || number(v[4], &shift))) return -1;
        if (imm > 65535 || shift % 16 || shift >= (wide ? 64U : 32U)) return -1;
        return word(a, sf | (eq(op, "movk") ? 0x72800000U : 0x52800000U) |
                       (unsigned int)(shift / 16) << 21 | (unsigned int)imm << 5 | d);
    }
    if (rn < 0) return -1;
    unsigned int n = (unsigned int)rn, dn = d | n << 5;
    if (eq(op, "cinc")) {
        int cond = condition(v[3]);
        if (cond < 0) return -1;
        return word(a, sf | 0x1a800400U | n << 16 | (unsigned int)(cond ^ 1) << 12 | dn);
    }
    if (eq(op, "mov")) return word(a, sf | ((eq(v[1], "sp") || eq(v[2], "sp")) ?
                                          0x11000000U | dn : 0x2a0003e0U | n << 16 | d));
    if (eq(op, "cmp")) return word(a, sf | 0x6b00001fU | d << 5 | n << 16);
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
        unsigned int top = op[3] == 'b' ? 7 : op[3] == 'h' ? 15 : 31;
        return word(a, (wide ? 0x80400000U : 0) | (op[0] == 's' ? 0x13000000U : 0x53000000U) | top << 10 | dn);
    }
    if (eq(op, "stp") || eq(op, "ldp")) {
        if (rm < 0 || (count > 4 && number(v[4], &imm)) || imm % 8 || imm + 512 > 1016) return -1;
        unsigned int mode = pre ? 0xa9800000U : post ? 0xa8800000U : 0xa9000000U;
        return word(a, mode | (op[0] == 'l' ? 1U << 22 : 0) | ((unsigned int)(imm >> 3) & 127) << 15 |
                       n << 10 | (unsigned int)rm << 5 | d);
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
    if ((op[0] == 'l' && op[1] == 'd') || (op[0] == 's' && op[1] == 't'))
        return memory_op(obj, op, d, n, wide, v[3], v[4], v[5]);
    if (rm < 0) {
        if (v[3][0] != '#') {
            if (!eq(op, "add") || !*v[3] || relocation(obj, v[3], ARM_PAGEOFF, MACH_PAGEOFF)) return -1;
        } else if (number(v[3], &imm)) return -1;
        if (eq(op, "add") || eq(op, "sub")) {
            if (imm > 4095) return -1;
            return word(a, sf | (op[0] == 's' ? 0x51000000U : 0x11000000U) | (unsigned int)imm << 10 | dn);
        }
        unsigned int width = wide ? 64 : 32;
        if (eq(op, "ror")) {
            if (imm >= width) return -1;
            return word(a, (wide ? 0x93c00000U : 0x13800000U) | n << 16 | (unsigned int)imm << 10 | dn);
        }
        if (eq(op, "and")) {
            unsigned int fields;
            if (logical_mask(imm, width, &fields)) return -1;
            return word(a, sf | 0x12000000U | fields | dn);
        }
        if (imm >= width || (!eq(op, "lsl") && !eq(op, "lsr") && !eq(op, "asr"))) return -1;
        unsigned int r = (unsigned int)imm, s = width - 1;
        if (eq(op, "lsl")) { s -= r; r = (width - r) % width; }
        return word(a, (wide ? 0x80400000U : 0) | (eq(op, "asr") ? 0x13000000U : 0x53000000U) |
                       r << 16 | s << 10 | dn);
    }
    unsigned int regs = dn | (unsigned int)rm << 16;
    if (eq(op, "umull")) {
        if (!wide || v[2][0] != 'w' || v[3][0] != 'w') return -1;
        return word(a, 0x9ba07c00U | regs);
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
        return ra < 0 ? -1 : word(a, sf | 0x1b000000U | (op[1] == 's' ? 0x8000U : 0) | (unsigned int)ra << 10 | regs);
    }
    if (eq(op, "orr") && count > 4) {
        if (!eq(v[4], "lsl") || number(v[5], &imm) || imm >= (wide ? 64U : 32U)) return -1;
        regs |= (unsigned int)imm << 10;
    }
    static const struct { char name[8]; unsigned int bits; } operations[] = {
        {"and",0x0a000000U}, {"orr",0x2a000000U}, {"eor",0x4a000000U},
        {"mul",0x1b007c00U}, {"udiv",0x1ac00800U}, {"sdiv",0x1ac00c00U},
        {"lsl",0x1ac02000U}, {"lsr",0x1ac02400U}, {"asr",0x1ac02800U},
        {"adds",0x2b000000U}, {"subs",0x6b000000U}, {"adc",0x1a000000U},
        {"sbc",0x5a000000U}, {"sbcs",0x7a000000U}, {"umulh",0x1bc07c00U},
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
        else if (a->current_section == OBJECT_SECTION_TEXT) status = instruction(obj, v, count, pre, post);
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

/* One unnamed MH_OBJECT segment with __text, __data and zero-fill __bss.
   Indices are shared by the nlist entries and external relocation records. */
static int write_macho(ArmObject *obj, int fd) {
    ObjectAssembler *a = obj->a;
    enum { SEGMENT = 32, BUILD = SEGMENT + 72 + 3 * 80, SYMTAB = BUILD + 24,
           DYSYMTAB = SYMTAB + 24, CONTENT = DYSYMTAB + 80 + 8 };
    const char names[][8] = {"", "__text", "__data", "__bss"};
    size_t sizes[] = {0, a->text_size, a->data_size, a->bss_size};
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
    tool_store_u32_le(seg + 64, 3);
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
            entry[5] = (unsigned char)s->section;
            tool_store_u64_le(entry + 8, addresses[s->section] + s->offset);
        }
        tool_store_u32_le(file + DYSYMTAB + 8 + group * 8, first);
        tool_store_u32_le(file + DYSYMTAB + 12 + group * 8, index - first);
    }
    for (unsigned int sec = 1; sec <= 3; ++sec) {
        unsigned char *h = seg + 72 + (sec - 1) * 80;
        rt_copy_string((char *)h, 16, names[sec]);
        rt_copy_string((char *)h + 16, 16, sec == 1 ? "__TEXT" : "__DATA");
        tool_store_u64_le(h + 32, addresses[sec]);
        tool_store_u64_le(h + 40, sizes[sec]);
        if (sec != 3) tool_store_u32_le(h + 48, (uint32_t)(CONTENT + addresses[sec]));
        tool_store_u32_le(h + 52, obj->alignment[sec]);
        tool_store_u32_le(h + 64, sec == 1 ? 0x80000400U : sec == 3 ? 1 : 0);
        size_t start = reloc;
        for (size_t i = a->reloc_count; i; --i) {
            const ObjectRelocation *r = &a->relocs[i-1];
            if ((unsigned int)r->section != sec) continue;
            int sym = object_writer_find_symbol(a, r->name);
            if (sym < 0) { rt_free(file); return -1; }
            uint32_t info = a->symbols[sym].sym_index | (1U << 27) | (r->type << 28);
            info |= (r->type == MACH_ABS ? 3U : 2U) << 25;
            if (r->type == MACH_CALL || r->type == MACH_PAGE || r->type == MACH_GOT) info |= 1U << 24;
            tool_store_u32_le(file + reloc, (uint32_t)r->offset);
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
    compiler_backend_init(&backend, target, function_sections, data_sections);
    backend.object_line = arm_line;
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
