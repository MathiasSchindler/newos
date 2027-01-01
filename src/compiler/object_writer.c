#include "object_writer_internal.h"

#include "source.h"

void object_writer_set_error(CompilerObjectWriter *writer, const char *message) {
    rt_copy_string(writer->error_message, sizeof(writer->error_message), message != 0 ? message : "object writer error");
}

static void set_error(CompilerObjectWriter *writer, const char *message) {
    object_writer_set_error(writer, message);
}

static const char *skip_spaces(const char *text) {
    while (*text == ' ' || *text == '\t') {
        text += 1;
    }
    return text;
}

static int names_equal(const char *lhs, const char *rhs) {
    return rt_strcmp(lhs, rhs) == 0;
}

static const char *find_top_level_comma(const char *text) {
    int depth = 0;

    while (*text != '\0') {
        if (*text == '(') {
            depth += 1;
        } else if (*text == ')') {
            if (depth > 0) {
                depth -= 1;
            }
        } else if (*text == ',' && depth == 0) {
            return text;
        }
        text += 1;
    }

    return 0;
}

static int starts_with(const char *text, const char *prefix) {
    size_t i = 0;

    while (prefix[i] != '\0') {
        if (text[i] != prefix[i]) {
            return 0;
        }
        i += 1U;
    }

    return 1;
}

static int parse_elf_section_directive(const char *line, ObjectSection *section_out) {
    const char *name;

    if (!starts_with(line, ".section ")) {
        return 0;
    }

    name = skip_spaces(line + 9);
    if (starts_with(name, ".text") && (name[5] == '\0' || name[5] == '.' || name[5] == ',')) {
        *section_out = OBJECT_SECTION_TEXT;
        return 1;
    }
    if (starts_with(name, ".data") && (name[5] == '\0' || name[5] == '.' || name[5] == ',')) {
        *section_out = OBJECT_SECTION_DATA;
        return 1;
    }
    if (starts_with(name, ".rodata") && (name[7] == '\0' || name[7] == '.' || name[7] == ',')) {
        *section_out = OBJECT_SECTION_DATA;
        return 1;
    }
    if (starts_with(name, ".bss") && (name[4] == '\0' || name[4] == '.' || name[4] == ',')) {
        *section_out = OBJECT_SECTION_BSS;
        return 1;
    }

    return -1;
}

static size_t string_length(const char *text) {
    return rt_strlen(text);
}

static int parse_signed_value(const char *text, long long *value_out) {
    unsigned long long magnitude = 0;
    int negative = 0;

    text = skip_spaces(text);
    if (*text == '-') {
        negative = 1;
        text += 1;
    } else if (*text == '+') {
        text += 1;
    }

    if (rt_parse_uint(text, &magnitude) != 0) {
        return -1;
    }

    *value_out = (long long)(negative ? 0ULL - magnitude : magnitude);
    return 0;
}

int object_writer_split_addend(char *name, int64_t *addend) {
    *addend = 0;
    char *p = name;
    while (*p && *p != '+' && *p != '-') ++p;
    if (!*p) return 0;
    if (p == name || parse_signed_value(p, addend)) return -1;
    *p = '\0';
    return 0;
}

static int parse_symbol_operand(const char *text, char *name_out, size_t name_size) {
    size_t length = 0U;

    text = skip_spaces(text);
    if (*text == '\0' || (*text >= '0' && *text <= '9') || *text == '-' || *text == '+') {
        return -1;
    }
    while (text[length] != '\0' && text[length] != ' ' && text[length] != '\t') {
        if (length + 1U >= name_size) {
            return -1;
        }
        name_out[length] = text[length];
        length += 1U;
    }
    name_out[length] = '\0';
    while (text[length] == ' ' || text[length] == '\t') {
        length += 1U;
    }
    return text[length] == '\0' && name_out[0] != '\0' ? 0 : -1;
}

static void write_u16_le(unsigned char *buffer, uint16_t value) {
    buffer[0] = (unsigned char)(value & 0xffU);
    buffer[1] = (unsigned char)((value >> 8) & 0xffU);
}

static void write_u32_le(unsigned char *buffer, uint32_t value) {
    buffer[0] = (unsigned char)(value & 0xffU);
    buffer[1] = (unsigned char)((value >> 8) & 0xffU);
    buffer[2] = (unsigned char)((value >> 16) & 0xffU);
    buffer[3] = (unsigned char)((value >> 24) & 0xffU);
}

static void write_u64_le(unsigned char *buffer, uint64_t value) {
    unsigned int i;

    for (i = 0; i < 8U; ++i) {
        buffer[i] = (unsigned char)((value >> (8U * i)) & 0xffU);
    }
}

static void write_i64_le(unsigned char *buffer, int64_t value) {
    write_u64_le(buffer, (uint64_t)value);
}

static void write_symbol_entry(unsigned char *entry, const ObjectSymbol *symbol, unsigned int binding) {
    rt_memset(entry, 0, ELF64_SYMBOL_SIZE);
    write_u32_le(entry + 0, symbol->name_offset);
    entry[4] = (unsigned char)((binding << 4) | (symbol->is_function ? STT_FUNC : STT_OBJECT));
    write_u16_le(entry + 6, symbol->defined ? (uint16_t)symbol->section : 0U);
    write_u64_le(entry + 8, (uint64_t)symbol->offset);
}

static void write_section_header(
    unsigned char *entry,
    uint32_t name,
    uint32_t type,
    uint64_t flags,
    uint64_t offset,
    uint64_t size,
    uint32_t link,
    uint32_t info,
    uint64_t align,
    uint64_t entsize
) {
    write_u32_le(entry + 0, name);
    write_u32_le(entry + 4, type);
    write_u64_le(entry + 8, flags);
    write_u64_le(entry + 24, offset);
    write_u64_le(entry + 32, size);
    write_u32_le(entry + 40, link);
    write_u32_le(entry + 44, info);
    write_u64_le(entry + 48, align);
    write_u64_le(entry + 56, entsize);
}

static void patch_i32_le(unsigned char *buffer, int32_t value) {
    write_u32_le(buffer, (uint32_t)value);
}

static int append_bytes(unsigned char *buffer, size_t *size, size_t capacity, const unsigned char *data, size_t count) {
    size_t i;

    if (*size + count > capacity) {
        return -1;
    }

    for (i = 0; i < count; ++i) {
        buffer[*size + i] = data[i];
    }
    *size += count;
    return 0;
}

static size_t current_section_size(const ObjectAssembler *assembler, ObjectSection section) {
    if (section == OBJECT_SECTION_TEXT) {
        return assembler->text_size;
    }
    if (section == OBJECT_SECTION_BSS) {
        return assembler->bss_size;
    }
    return assembler->data_size;
}

static int append_byte(ObjectAssembler *assembler, ObjectSection section, unsigned char byte) {
    if (section == OBJECT_SECTION_TEXT) {
        return append_bytes(assembler->text, &assembler->text_size, sizeof(assembler->text), &byte, 1U);
    }
    if (section == OBJECT_SECTION_DATA) {
        return append_bytes(assembler->data, &assembler->data_size, sizeof(assembler->data), &byte, 1U);
    }
    return -1;
}

static int append_zero_fill(ObjectAssembler *assembler, ObjectSection section, size_t count) {
    if (section == OBJECT_SECTION_BSS) {
        if (assembler->bss_size + count < assembler->bss_size) {
            return -1;
        }
        assembler->bss_size += count;
        return 0;
    }

    while (count > 0U) {
        if (append_byte(assembler, section, 0U) != 0) {
            return -1;
        }
        count -= 1U;
    }

    return 0;
}

static int append_u32(ObjectAssembler *assembler, ObjectSection section, uint32_t value) {
    unsigned char bytes[4];
    write_u32_le(bytes, value);
    if (section == OBJECT_SECTION_TEXT) {
        return append_bytes(assembler->text, &assembler->text_size, sizeof(assembler->text), bytes, sizeof(bytes));
    }
    if (section == OBJECT_SECTION_DATA) {
        return append_bytes(assembler->data, &assembler->data_size, sizeof(assembler->data), bytes, sizeof(bytes));
    }
    return -1;
}

static int append_u64(ObjectAssembler *assembler, ObjectSection section, uint64_t value) {
    unsigned char bytes[8];
    write_u64_le(bytes, value);
    if (section == OBJECT_SECTION_TEXT) {
        return append_bytes(assembler->text, &assembler->text_size, sizeof(assembler->text), bytes, sizeof(bytes));
    }
    if (section == OBJECT_SECTION_DATA) {
        return append_bytes(assembler->data, &assembler->data_size, sizeof(assembler->data), bytes, sizeof(bytes));
    }
    return -1;
}

typedef enum {
    X86_REG, X86_XMM, X86_IMM, X86_MEM, X86_RIP
} X86OperandKind;

typedef struct {
    X86OperandKind kind;
    int width;
    int reg;
    int index;
    int scale_bits;
    int64_t value;
    char symbol[128];
} X86Operand;

static int x86_register(const char *text, int *width) {
    static const char names[][4] = {
        "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
        "ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi"
    };
    int i;
    if (*text != '%') return -1;
    ++text;
    if (*text == 'r' && text[1] >= '0' && text[1] <= '9') {
        ++text;
        i = *text++ - '0';
        if (i == 1 && *text >= '0' && *text <= '5') i = 10 + *text++ - '0';
        if (i < 8) return -1;
        if (!*text) *width = 8;
        else if (text[1]) return -1;
        else if (*text == 'd') *width = 4;
        else if (*text == 'w') *width = 2;
        else if (*text == 'b') *width = 1;
        else return -1;
        return i;
    }
    for (i = 0; i < 32; ++i) {
        if (names_equal(text, names[i])) {
            *width = 1 << (i / 8);
            return i & 7;
        }
    }
    return -1;
}

static int x86_number(const char *text, int64_t *value, int immediate) {
    if (parse_signed_value(text, value)) return -1;
    /* A full-width immediate may also be written as an unsigned bit pattern. */
    if (*text == '-') return *value > 0 ? -1 : 0;
    return !immediate && *value < 0 ? -1 : 0;
}

static int x86_symbol(char *text, X86Operand *op) {
    size_t i;
    if (!*text || (*text >= '0' && *text <= '9')) return -1;
    op->value = 0;
    for (i = 0; text[i] && text[i] != '+' && text[i] != '-'; ++i) {
        char c = text[i];
        if (i + 1 >= sizeof(op->symbol) ||
            !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$')) return -1;
        op->symbol[i] = c;
    }
    if (!i || (i >= COMPILER_IR_NAME_CAPACITY && !starts_with(text, ".L"))) return -1;
    if (text[i] && (x86_number(text + i, &op->value, 0) ||
                    op->value < -2147483648LL || op->value > 2147483647LL)) return -1;
    op->symbol[i] = '\0';
    return 0;
}

static int x86_operand(char *text, X86Operand *op) {
    char *base;
    char *end;
    char *index;
    int width;
    op->width = 0;
    op->reg = 0;
    op->index = -1;
    op->scale_bits = 0;
    op->value = 0;
    if (*text == '$') {
        op->kind = X86_IMM;
        return x86_number(text + 1, &op->value, 1);
    }
    if (starts_with(text, "%xmm")) {
        unsigned long long number;
        if (rt_parse_uint(text + 4, &number) || number > 15) return -1;
        op->kind = X86_XMM;
        op->reg = (int)number;
        return 0;
    }
    if (*text == '%') {
        op->kind = X86_REG;
        op->reg = x86_register(text, &op->width);
        return op->reg < 0 ? -1 : 0;
    }
    base = text;
    while (*base && *base != '(') ++base;
    if (!*base) return -1;
    *base++ = '\0';
    if (names_equal(base, "%rip)")) {
        op->kind = X86_RIP;
        return x86_symbol(text, op);
    }
    op->kind = X86_MEM;
    if (*text && (x86_number(text, &op->value, 0) ||
                  op->value < -2147483648LL || op->value > 2147483647LL)) return -1;
    end = base;
    while (*end && *end != ')') ++end;
    if (!*end || end[1]) return -1;
    *end = '\0';
    index = base;
    while (*index && *index != ',') ++index;
    if (*index) {
        char *scale;
        *index++ = '\0';
        scale = index;
        while (*scale && *scale != ',') ++scale;
        if (*scale) {
            *scale++ = '\0';
            if (names_equal(scale, "2")) op->scale_bits = 1;
            else if (names_equal(scale, "4")) op->scale_bits = 2;
            else if (names_equal(scale, "8")) op->scale_bits = 3;
            else if (!names_equal(scale, "1")) return -1;
        }
        op->index = x86_register(skip_spaces(index), &width);
        if (op->index < 0 || op->index == 4 || width != 8) return -1;
    }
    op->reg = x86_register(skip_spaces(base), &width);
    return op->reg < 0 || width != 8 ? -1 : 0;
}

static int x86_byte(ObjectAssembler *a, int value) {
    return append_byte(a, OBJECT_SECTION_TEXT, (unsigned char)value);
}

static int x86_opcode(ObjectAssembler *a, int opcode) {
    if (opcode > 255 && x86_byte(a, opcode >> 8)) return -1;
    return x86_byte(a, opcode);
}

static int x86_prefix(ObjectAssembler *a, int width, int reg, const X86Operand *rm) {
    int rex = 0x40;
    if (width == 2 && x86_byte(a, 0x66)) return -1;
    if (width == 8) rex |= 8;
    if (reg >= 8) rex |= 4;
    if (rm->index >= 8) rex |= 2;
    if (rm->reg >= 8) rex |= 1;
    /* Without REX, byte register numbers 4..7 denote AH..BH instead of SPL..DIL. */
    if (rex != 0x40 || (width == 1 && reg >= 4) || (rm->width == 1 && rm->reg >= 4))
        return x86_byte(a, rex);
    return 0;
}

static int x86_relative(ObjectAssembler *a, const X86Operand *op, uint32_t type, int trailing) {
    size_t offset = a->text_size;
    if (append_u32(a, OBJECT_SECTION_TEXT, 0)) return -1;
    /* The CPU's PC is past both disp32 and any following immediate. */
    return object_writer_add_fixup(a, op->symbol, offset, type, op->value - 4 - trailing);
}

static int x86_rm(ObjectAssembler *a, int width, int opcode, int reg, const X86Operand *rm, int trailing) {
    int bits = (reg & 7) << 3;
    int base = rm->reg & 7;
    int mod;
    int sib;
    if (x86_prefix(a, width, reg, rm) || x86_opcode(a, opcode)) return -1;
    if (rm->kind == X86_REG || rm->kind == X86_XMM)
        return x86_byte(a, 0xc0 | bits | base);
    if (rm->kind == X86_RIP) {
        if (x86_byte(a, bits | 5)) return -1;
        return x86_relative(a, rm, R_X86_64_PC32, trailing);
    }
    if (rm->kind != X86_MEM) return -1;
    mod = rm->value == 0 && base != 5 ? 0 : (rm->value >= -128 && rm->value <= 127 ? 1 : 2);
    sib = base == 4 || rm->index >= 0;
    if (x86_byte(a, (mod << 6) | bits | (sib ? 4 : base))) return -1;
    if (sib) {
        int index = rm->index < 0 ? 4 : rm->index & 7;
        if (x86_byte(a, (rm->scale_bits << 6) | (index << 3) | base)) return -1;
    }
    if (mod == 1) return x86_byte(a, (int)rm->value);
    if (mod == 2) return append_u32(a, OBJECT_SECTION_TEXT, (uint32_t)rm->value);
    return 0;
}

static int x86_immediate(ObjectAssembler *a, int size, int64_t value) {
    if (size == 1 && value >= -128 && value <= 255) return x86_byte(a, (int)value);
    if (size == 2 && value >= -32768 && value <= 65535) {
        if (x86_byte(a, (int)value)) return -1;
        return x86_byte(a, (int)((uint16_t)value >> 8));
    }
    if (size == 4 && value >= -2147483648LL && value <= 4294967295LL)
        return append_u32(a, OBJECT_SECTION_TEXT, (uint32_t)value);
    if (size == 8) return append_u64(a, OBJECT_SECTION_TEXT, (uint64_t)value);
    return -1;
}

static int x86_condition(const char *suffix) {
    static const char names[][3] = {
        "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
    };
    int i;
    if (names_equal(suffix, "z")) return 4;
    if (names_equal(suffix, "nz")) return 5;
    for (i = 0; i < 16; ++i)
        if (names_equal(suffix, names[i])) return i;
    return -1;
}

static int x86_branch(ObjectAssembler *a, const char *mnemonic, char *target) {
    X86Operand op;
    int call = names_equal(mnemonic, "call");
    int jump = names_equal(mnemonic, "jmp");
    int opcode;
    if (call || jump) {
        if (*target == '*') {
            if (x86_operand(target + 1, &op) || op.kind != X86_REG || op.width != 8) return -1;
            return x86_rm(a, 0, 0xff, call ? 2 : 4, &op, 0);
        }
        opcode = call ? 0xe8 : 0xe9;
    } else {
        int cc = x86_condition(mnemonic + 1);
        if (cc < 0) return -1;
        opcode = 0x0f80 + cc;
    }
    if (target[0] >= '0' && target[0] <= '9' && (target[1] == 'b' || target[1] == 'f') && !target[2]) {
        op.symbol[0] = target[0];
        op.symbol[1] = '\0';
        op.value = 0;
    } else if (x86_symbol(target, &op)) return -1;
    if (x86_opcode(a, opcode)) return -1;
    return x86_relative(a, &op, R_X86_64_PLT32, 0);
}

static int x86_memory(const X86Operand *op) {
    return op->kind == X86_MEM || op->kind == X86_RIP;
}

static int x86_fits_i32(int64_t value) {
    return value >= -2147483648LL && value <= 2147483647LL;
}

static int x86_move_imm(ObjectAssembler *a, int width, int absolute, int64_t value, const X86Operand *dst) {
    if (absolute || (width == 8 && !x86_fits_i32(value))) {
        if (dst->kind != X86_REG || x86_prefix(a, 8, 0, dst) || x86_byte(a, 0xb8 + (dst->reg & 7))) return -1;
        return x86_immediate(a, 8, value);
    }
    if (width != 8 && dst->kind == X86_REG) {
        if (x86_prefix(a, width, 0, dst) || x86_byte(a, (width == 1 ? 0xb0 : 0xb8) + (dst->reg & 7))) return -1;
        return x86_immediate(a, width, value);
    }
    int size = width == 8 ? 4 : width;
    if (x86_rm(a, width, width == 1 ? 0xc6 : 0xc7, 0, dst, size)) return -1;
    return x86_immediate(a, size, value);
}

static int x86_alu(ObjectAssembler *a, int width, int group, const X86Operand *src, const X86Operand *dst) {
    int opcode = group * 8 + (width != 1);
    if (src->kind == X86_IMM) {
        int64_t value = src->value;
        int size = width == 8 ? 4 : width;
        int small = width != 1 && value >= -128 && value <= 127;
        if (width == 8 && !x86_fits_i32(value)) return -1;
        if (small) size = 1;
        if (!small && dst->kind == X86_REG && dst->reg == 0) {
            if (x86_prefix(a, width, 0, dst) || x86_byte(a, opcode + 4)) return -1;
        } else if (x86_rm(a, width, small ? 0x83 : (width == 1 ? 0x80 : 0x81), group, dst, size)) return -1;
        return x86_immediate(a, size, value);
    }
    if (src->kind == X86_REG) return x86_rm(a, width, opcode, src->reg, dst, 0);
    if (dst->kind == X86_REG) return x86_rm(a, width, opcode + 2, dst->reg, src, 0);
    return -1;
}

static int x86_sse(ObjectAssembler *a, const char *name, const X86Operand *src, const X86Operand *dst) {
    if (names_equal(name, "movq")) {
        if (x86_byte(a, 0x66)) return -1;
        if (dst->kind == X86_XMM && src->width == 8)
            return x86_rm(a, 8, 0x0f6e, dst->reg, src, 0);
        if (src->kind == X86_XMM && dst->width == 8)
            return x86_rm(a, 8, 0x0f7e, src->reg, dst, 0);
        return -1;
    }
    if (names_equal(name, "cvtsi2sdq") && src->width == 8 && dst->kind == X86_XMM) {
        if (x86_byte(a, 0xf2)) return -1;
        return x86_rm(a, 8, 0x0f2a, dst->reg, src, 0);
    }
    if (names_equal(name, "cvttsd2siq") && src->kind == X86_XMM && dst->width == 8) {
        if (x86_byte(a, 0xf2)) return -1;
        return x86_rm(a, 8, 0x0f2c, dst->reg, src, 0);
    }
    if (src->kind != X86_XMM || dst->kind != X86_XMM) return -1;
    int opcode;
    if (names_equal(name, "addsd")) opcode = 0x0f58;
    else if (names_equal(name, "mulsd")) opcode = 0x0f59;
    else if (names_equal(name, "subsd")) opcode = 0x0f5c;
    else if (names_equal(name, "divsd")) opcode = 0x0f5e;
    else if (names_equal(name, "ucomisd")) opcode = 0x0f2e;
    else return -1;
    if (x86_byte(a, opcode == 0x0f2e ? 0x66 : 0xf2)) return -1;
    return x86_rm(a, 0, opcode, dst->reg, src, 0);
}

static int x86_width(char suffix) {
    if (suffix == 'b') return 1;
    if (suffix == 'w') return 2;
    if (suffix == 'l') return 4;
    if (suffix == 'q') return 8;
    return 0;
}

static int x86_extend(ObjectAssembler *a, const char *name, const X86Operand *src, const X86Operand *dst) {
    int from = x86_width(name[4]);
    int to = x86_width(name[5]);
    int sign = name[3] == 's';
    if (!from || from >= to || dst->width != to || (!x86_memory(src) && src->width != from)) return -1;
    if (from == 4) {
        if (!sign) return -1;
        return x86_rm(a, to, 0x63, dst->reg, src, 0);
    }
    return x86_rm(a, to, (sign ? 0x0fbe : 0x0fb6) + (from == 2), dst->reg, src, 0);
}

static int x86_unary(ObjectAssembler *a, const char *name, const X86Operand *arg) {
    int push = names_equal(name, "pushq") || names_equal(name, "push");
    if (push || names_equal(name, "popq") || names_equal(name, "pop")) {
        if (push && arg->kind == X86_IMM) {
            int small = arg->value >= -128 && arg->value <= 127;
            if (!x86_fits_i32(arg->value) || x86_byte(a, small ? 0x6a : 0x68)) return -1;
            return x86_immediate(a, small ? 1 : 4, arg->value);
        }
        if (arg->width != 8 || x86_prefix(a, 0, 0, arg)) return -1;
        return x86_byte(a, (push ? 0x50 : 0x58) + (arg->reg & 7));
    }
    if (starts_with(name, "set")) {
        int cc = x86_condition(name + 3);
        if (cc < 0 || arg->width != 1) return -1;
        return x86_rm(a, 1, 0x0f90 + cc, 0, arg, 0);
    }
    if (arg->width != 8 && !x86_memory(arg)) return -1;
    int group;
    if (names_equal(name, "notq")) group = 2;
    else if (names_equal(name, "negq")) group = 3;
    else if (names_equal(name, "mulq")) group = 4;
    else if (names_equal(name, "imulq")) group = 5;
    else if (names_equal(name, "divq")) group = 6;
    else if (names_equal(name, "idivq")) group = 7;
    else return -1;
    return x86_rm(a, 8, 0xf7, group, arg, 0);
}

static int x86_ternary(ObjectAssembler *a, const char *name, const X86Operand *args) {
    const X86Operand *src = &args[1];
    const X86Operand *dst = &args[2];
    int64_t imm = args[0].value;
    if (args[0].kind != X86_IMM || !x86_fits_i32(imm)) return -1;
    if (names_equal(name, "imulq")) {
        int small = imm >= -128 && imm <= 127;
        if (dst->width != 8 || (src->width != 8 && !x86_memory(src)) ||
            x86_rm(a, 8, small ? 0x6b : 0x69, dst->reg, src, small ? 1 : 4)) return -1;
        return x86_immediate(a, small ? 1 : 4, imm);
    }
    if (names_equal(name, "shldq") || names_equal(name, "shrdq")) {
        int opcode = names_equal(name, "shldq") ? 0x0fa4 : 0x0fac;
        if (src->width != 8 || dst->width != 8 || imm < 0 || imm > 255 ||
            x86_rm(a, 8, opcode, src->reg, dst, 1)) return -1;
        return x86_byte(a, (int)imm);
    }
    return -1;
}

static int x86_shift(ObjectAssembler *a, int width, int group, const X86Operand *src, const X86Operand *dst) {
    int wide = width != 1;
    if (src->width == 1 && src->reg == 1) return x86_rm(a, width, 0xd2 + wide, group, dst, 0);
    if (src->kind != X86_IMM || src->value < 0 || src->value > 255) return -1;
    if (src->value == 1) return x86_rm(a, width, 0xd0 + wide, group, dst, 0);
    if (x86_rm(a, width, 0xc0 + wide, group, dst, 1)) return -1;
    return x86_byte(a, (int)src->value);
}

static int x86_binary(ObjectAssembler *a, char *name, int locked, const X86Operand *src, const X86Operand *dst) {
    static const char alu[][4] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    size_t length = string_length(name);
    int width;
    int i;
    if (dst->kind == X86_IMM) return -1;
    if (src->kind == X86_XMM || dst->kind == X86_XMM)
        return locked ? -1 : x86_sse(a, name, src, dst);
    if (length == 6 && (starts_with(name, "movs") || starts_with(name, "movz")))
        return locked ? -1 : x86_extend(a, name, src, dst);
    if (names_equal(name, "mov") || names_equal(name, "lea") || names_equal(name, "xor") ||
        names_equal(name, "sub") || names_equal(name, "test")) {
        width = dst->width ? dst->width : src->width;
    } else {
        width = x86_width(name[length - 1]);
        --length;
        name[length] = '\0';
    }
    if (!width || (dst->width && dst->width != width)) return -1;
    if (!locked) {
        if (names_equal(name, "ror")) return x86_shift(a, width, 1, src, dst);
        if (names_equal(name, "sal") || names_equal(name, "shl")) return x86_shift(a, width, 4, src, dst);
        if (names_equal(name, "shr")) return x86_shift(a, width, 5, src, dst);
        if (names_equal(name, "sar")) return x86_shift(a, width, 7, src, dst);
    }
    if (src->width && src->width != width) return -1;
    if (locked || names_equal(name, "xchg")) {
        int opcode;
        if (src->kind != X86_REG || !x86_memory(dst)) return -1;
        if (names_equal(name, "xchg")) opcode = 0x86;
        else if (names_equal(name, "xadd")) opcode = 0x0fc0;
        else if (names_equal(name, "cmpxchg")) opcode = 0x0fb0;
        else return -1;
        if (locked && width == 2) {
            if (x86_byte(a, 0x66)) return -1;
            width = 4;
        }
        if (locked && x86_byte(a, 0xf0)) return -1;
        return x86_rm(a, width, opcode + (width != 1), src->reg, dst, 0);
    }
    if (names_equal(name, "movabs")) {
        if (width != 8 || src->kind != X86_IMM || dst->kind != X86_REG) return -1;
        return x86_move_imm(a, width, 1, src->value, dst);
    }
    if (names_equal(name, "mov")) {
        if (src->kind == X86_IMM) return x86_move_imm(a, width, 0, src->value, dst);
        if (src->kind == X86_REG) return x86_rm(a, width, width == 1 ? 0x88 : 0x89, src->reg, dst, 0);
        if (dst->kind == X86_REG) return x86_rm(a, width, width == 1 ? 0x8a : 0x8b, dst->reg, src, 0);
        return -1;
    }
    if (names_equal(name, "lea") && width != 1 && x86_memory(src) && dst->kind == X86_REG)
        return x86_rm(a, width, 0x8d, dst->reg, src, 0);
    if (names_equal(name, "test") && src->kind == X86_REG)
        return x86_rm(a, width, width == 1 ? 0x84 : 0x85, src->reg, dst, 0);
    if (names_equal(name, "imul") && width != 1 && dst->kind == X86_REG && src->kind != X86_IMM)
        return x86_rm(a, width, 0x0faf, dst->reg, src, 0);
    for (i = 0; i < 8; ++i)
        if (names_equal(name, alu[i])) return x86_alu(a, width, i, src, dst);

    return -1;
}

static int assemble_instruction(ObjectAssembler *a, const char *line) {
    char name[16];
    X86Operand args[3];
    size_t length = 0;
    int count = 0;
    int locked = starts_with(line, "lock ");
    if (names_equal(line, "leave")) return x86_byte(a, 0xc9);
    if (names_equal(line, "ret")) return x86_byte(a, 0xc3);
    if (names_equal(line, "pause")) return x86_opcode(a, 0xf390);
    if (names_equal(line, "syscall")) return x86_opcode(a, 0x0f05);
    if (names_equal(line, "cqto")) return x86_opcode(a, 0x4899);
    if (names_equal(line, "rep movsb")) return x86_opcode(a, 0xf3a4);
    if (names_equal(line, "rep stosb")) return x86_opcode(a, 0xf3aa);
    if (names_equal(line, "mfence")) return x86_opcode(a, 0x0fae) || x86_byte(a, 0xf0) ? -1 : 0;
    if (locked) line = skip_spaces(line + 5);
    while (*line && *line != ' ' && *line != '\t') {
        if (length + 1 >= sizeof(name)) return -1;
        name[length++] = *line++;
    }
    name[length] = '\0';
    line = skip_spaces(line);
    if (!length || !*line) return -1;
    for (;;) {
        char operand[128];
        const char *comma = find_top_level_comma(line);
        size_t size = comma ? (size_t)(comma - line) : string_length(line);
        while (size && (line[size - 1] == ' ' || line[size - 1] == '\t')) --size;
        if (!size || size >= sizeof(operand) || count == 3) return -1;
        memcpy(operand, line, size);
        operand[size] = '\0';
        if (name[0] == 'j' || names_equal(name, "call"))
            return locked || comma ? -1 : x86_branch(a, name, operand);
        if (x86_operand(operand, &args[count])) return -1;
        ++count;
        if (!comma) break;
        line = skip_spaces(comma + 1);
    }
    if (count == 2) return x86_binary(a, name, locked, &args[0], &args[1]);
    if (locked) return -1;
    if (count == 1) return x86_unary(a, name, &args[0]);
    return x86_ternary(a, name, args);
}

static int append_asciz_directive(ObjectAssembler *assembler, const char *text) {
    const char *cursor = skip_spaces(text);

    if (assembler->current_section != OBJECT_SECTION_DATA || *cursor != '"') {
        return -1;
    }

    cursor += 1;
    while (*cursor != '\0' && *cursor != '"') {
        unsigned char byte = (unsigned char)*cursor;

        if (*cursor == '\\' && cursor[1] != '\0') {
            cursor += 1;
            if (*cursor == 'n') byte = (unsigned char)'\n';
            else if (*cursor == 'r') byte = (unsigned char)'\r';
            else if (*cursor == 't') byte = (unsigned char)'\t';
            else if (*cursor == 'v') byte = (unsigned char)'\v';
            else if (*cursor == 'f') byte = (unsigned char)'\f';
            else if (*cursor == '0') byte = 0U;
            else byte = (unsigned char)*cursor;
        }

        if (append_byte(assembler, OBJECT_SECTION_DATA, byte) != 0) {
            return -1;
        }
        cursor += 1;
    }

    if (*cursor != '"') {
        return -1;
    }

    return append_byte(assembler, OBJECT_SECTION_DATA, 0U);
}

/* Encoders append to three physical buffers. Each named ELF section owns
   a slice, so switching sections never copies code or invalidates fixups. */
int object_writer_section(ObjectAssembler *a, const char *name, ObjectSection kind) {
    size_t len = 0;
    while (name[len] && name[len] != ',') ++len;
    if (!kind || !len || len >= sizeof(a->fragments[0].name)) return -1;
    a->current_section = kind;
    size_t pos = current_section_size(a, kind);
    if (a->active[kind]) {
        ObjectFragment *prev = &a->fragments[a->active[kind]];
        if (rt_strlen(prev->name) == len && !rt_strncmp(prev->name, name, len)) return 0;
        prev->size = pos - prev->start;
    }
    if (a->fragment_count + 1 >= OBJECT_WRITER_MAX_SECTIONS) {
        set_error(a->writer, "too many ELF sections");
        return -1;
    }
    a->active[kind] = ++a->fragment_count;
    ObjectFragment *f = &a->fragments[a->fragment_count];
    rt_memset(f, 0, sizeof(*f));
    memcpy(f->name, name, len);
    f->kind = kind;
    f->start = pos;
    f->align = 1;
    return 0;
}

static int x86_line(void *context, const char *raw_line) {
    ObjectAssembler *assembler = context;
    const char *line = skip_spaces(raw_line);
    if (!*line || *line == '#') return 0;
    if (names_equal(line, ".text")) return object_writer_section(assembler, line, OBJECT_SECTION_TEXT);
    if (names_equal(line, ".data")) return object_writer_section(assembler, line, OBJECT_SECTION_DATA);
    if (names_equal(line, ".bss")) return object_writer_section(assembler, line, OBJECT_SECTION_BSS);
    if (starts_with(line, ".p2align ") || starts_with(line, ".balign ")) {
        int power = line[1] == 'p';
        unsigned long long value;
        if (!assembler->current_section || rt_parse_uint(line + (power ? 9 : 8), &value) ||
            value > (power ? 12U : 4096U))
            return -1;
        size_t alignment = power ? 1U << value : (size_t)value;
        if (!alignment || (alignment & (alignment - 1))) return -1;
        ObjectFragment *f = &assembler->fragments[assembler->active[assembler->current_section]];
        if (alignment > f->align) f->align = alignment;
        size_t padding = (f->start - current_section_size(assembler, f->kind)) & (alignment - 1);
        if (f->kind != OBJECT_SECTION_TEXT) return append_zero_fill(assembler, f->kind, padding);
        while (padding--)
            if (append_byte(assembler, f->kind, 0x90)) return -1;
        return 0;
    }
    if (starts_with(line, ".section ")) {
        ObjectSection section;
        if (parse_elf_section_directive(line, &section) <= 0) {
            set_error(assembler->writer, "unsupported ELF section directive");
            return -1;
        }
        return object_writer_section(assembler, skip_spaces(line + 9), section);
    }
    if (starts_with(line, ".globl ") || starts_with(line, ".global ")) {
        int symbol_index = object_writer_get_symbol(assembler, line + (starts_with(line, ".globl ") ? 7 : 8));
        if (symbol_index < 0) {
            return -1;
        }
        assembler->symbols[symbol_index].global = 1;
        return 0;
    }
    if (starts_with(line, ".extern ")) {
        int symbol_index = object_writer_get_symbol(assembler, line + 8);
        if (symbol_index < 0) {
            return -1;
        }
        assembler->symbols[symbol_index].global = 1;
        return 0;
    }
    if (line[0] == '.') {
        size_t line_len = string_length(line);
        if (line_len > 0 && line[line_len - 1] == ':') {
            char name[128];
            size_t i;
            size_t offset = current_section_size(assembler, assembler->current_section);
            if (line_len > sizeof(name) ||
                (assembler->current_section != OBJECT_SECTION_TEXT && line_len > COMPILER_IR_NAME_CAPACITY)) {
                set_error(assembler->writer, "assembly label exceeds object writer capacity");
                return -1;
            }

            for (i = 0; i + 1 < line_len && i + 1 < sizeof(name); ++i) {
                name[i] = line[i];
            }
            name[i] = '\0';
            if (object_writer_add_label(assembler, name, assembler->current_section, offset) != 0) {
                return -1;
            }
            if (assembler->current_section != OBJECT_SECTION_TEXT &&
                assembler->current_section != OBJECT_SECTION_NONE) {
                int symbol_index = object_writer_get_symbol(assembler, name);
                if (symbol_index < 0) {
                    return -1;
                }
                assembler->symbols[symbol_index].section = assembler->current_section;
                assembler->symbols[symbol_index].fragment = assembler->active[assembler->current_section];
                assembler->symbols[symbol_index].offset = current_section_size(assembler, assembler->current_section);
                assembler->symbols[symbol_index].defined = 1;
                assembler->symbols[symbol_index].is_function = 0;
            }
            return 0;
        }
    }
    if (line[string_length(line) - 1] == ':') {
        char name[COMPILER_IR_NAME_CAPACITY];
        int symbol_index;
        size_t i;
        size_t line_len = string_length(line);

        for (i = 0; i + 1 < line_len && i + 1 < sizeof(name); ++i) {
            name[i] = line[i];
        }
        name[i] = '\0';

        symbol_index = object_writer_get_symbol(assembler, name);
        if (symbol_index < 0) {
            return -1;
        }
        assembler->symbols[symbol_index].section = assembler->current_section;
        assembler->symbols[symbol_index].fragment = assembler->active[assembler->current_section];
        assembler->symbols[symbol_index].offset = current_section_size(assembler, assembler->current_section);
        assembler->symbols[symbol_index].defined = 1;
        assembler->symbols[symbol_index].is_function = assembler->current_section == OBJECT_SECTION_TEXT;
        return 0;
    }
    if (starts_with(line, ".zero ")) {
        unsigned long long count = 0ULL;
        if ((assembler->current_section != OBJECT_SECTION_DATA && assembler->current_section != OBJECT_SECTION_BSS) ||
            rt_parse_uint(skip_spaces(line + 6), &count) != 0 ||
            append_zero_fill(assembler, assembler->current_section, (size_t)count) != 0) {
            set_error(assembler->writer, "unsupported .zero initializer");
            return -1;
        }
        return 0;
    }
    if (starts_with(line, ".quad ")) {
        long long value = 0;
        char name[COMPILER_IR_NAME_CAPACITY];

        if (assembler->current_section != OBJECT_SECTION_DATA) {
            set_error(assembler->writer, "unsupported .quad initializer");
            return -1;
        }
        if (parse_signed_value(line + 6, &value) == 0) {
            if (append_u64(assembler, OBJECT_SECTION_DATA, (uint64_t)value) != 0) {
                set_error(assembler->writer, "unsupported .quad initializer");
                return -1;
            }
        } else if (parse_symbol_operand(line + 6, name, sizeof(name)) == 0) {
            int64_t addend;
            if (object_writer_split_addend(name, &addend)) {
                set_error(assembler->writer, "invalid .quad symbol addend");
                return -1;
            }
            int symbol_index = object_writer_get_symbol(assembler, name);
            size_t offset = assembler->data_size;

            if (symbol_index < 0 || append_u64(assembler, OBJECT_SECTION_DATA, 0U) != 0) {
                return -1;
            }
            if (object_writer_add_relocation(assembler, OBJECT_SECTION_DATA, name, offset, R_X86_64_64, addend) != 0) {
                return -1;
            }
        } else {
            set_error(assembler->writer, "unsupported .quad initializer");
            return -1;
        }
        return 0;
    }
    if (starts_with(line, ".long ")) {
        long long value = 0;
        if (assembler->current_section != OBJECT_SECTION_DATA || parse_signed_value(line + 6, &value) != 0 ||
            append_u32(assembler, OBJECT_SECTION_DATA, (uint32_t)(int32_t)value) != 0) {
            set_error(assembler->writer, "unsupported .long initializer");
            return -1;
        }
        return 0;
    }
    if (starts_with(line, ".short ")) {
        long long value;
        if (assembler->current_section != OBJECT_SECTION_DATA || parse_signed_value(line + 7, &value)) return -1;
        return append_byte(assembler, OBJECT_SECTION_DATA, (unsigned char)value) ||
                       append_byte(assembler, OBJECT_SECTION_DATA, (unsigned char)((uint64_t)value >> 8))
                   ? -1
                   : 0;
    }
    if (starts_with(line, ".byte ")) {
        long long value = 0;
        if (assembler->current_section != OBJECT_SECTION_DATA || parse_signed_value(line + 6, &value) != 0 ||
            append_byte(assembler, OBJECT_SECTION_DATA, (unsigned char)value) != 0) {
            set_error(assembler->writer, "unsupported .byte initializer");
            return -1;
        }
        return 0;
    }
    if (starts_with(line, ".asciz ")) {
        if (append_asciz_directive(assembler, line + 7) != 0) {
            set_error(assembler->writer, "unsupported .asciz initializer");
            return -1;
        }
        return 0;
    }

    if (assembler->current_section != OBJECT_SECTION_TEXT || assemble_instruction(assembler, line) != 0) {
        if (assembler->writer->error_message[0] == '\0') {
            set_error(assembler->writer, "cannot encode x86-64: ");
        }
        size_t n = rt_strlen(assembler->writer->error_message);
        rt_copy_string(assembler->writer->error_message + n, COMPILER_ERROR_CAPACITY - n, line);
        return -1;
    }
    return 0;
}

static int resolve_fixups(ObjectAssembler *assembler) {
    size_t i;

    for (i = 0; i < assembler->fixup_count; ++i) {
        ObjectFixup *fixup = &assembler->fixups[i];
        int label_index = object_writer_find_label(assembler, fixup->name);
        int symbol_index = object_writer_find_symbol(assembler, fixup->name);

        if (label_index >= 0 && assembler->labels[label_index].fragment == fixup->fragment) {
            int64_t delta = (int64_t)assembler->labels[label_index].offset + fixup->addend - (int64_t)fixup->offset;
            patch_i32_le(assembler->text + fixup->offset, (int32_t)delta);
            continue;
        }

        if (symbol_index >= 0 &&
            assembler->symbols[symbol_index].defined &&
            assembler->symbols[symbol_index].fragment == fixup->fragment) {
            int64_t delta = (int64_t)assembler->symbols[symbol_index].offset + fixup->addend - (int64_t)fixup->offset;
            patch_i32_le(assembler->text + fixup->offset, (int32_t)delta);
            continue;
        }

        if (symbol_index < 0) {
            symbol_index = object_writer_get_symbol(assembler, fixup->name);
            if (symbol_index < 0) {
                return -1;
            }
        }

        if (!assembler->symbols[symbol_index].defined) {
            assembler->symbols[symbol_index].global = 1;
        }

        if (object_writer_add_relocation(assembler, OBJECT_SECTION_TEXT, fixup->name, fixup->offset, fixup->type, fixup->addend) != 0) {
            return -1;
        }
        assembler->relocs[assembler->reloc_count - 1].fragment = fixup->fragment;
    }

    return 0;
}

static int add_string(unsigned char *buffer, size_t *size, size_t capacity, const char *text, uint32_t *offset_out) {
    size_t i = 0;
    size_t start = *size;

    if (*size + string_length(text) + 1 > capacity) {
        return -1;
    }

    while (text[i] != '\0') {
        buffer[*size] = (unsigned char)text[i];
        *size += 1U;
        i += 1U;
    }
    buffer[*size] = 0U;
    *size += 1U;
    *offset_out = (uint32_t)start;
    return 0;
}

static size_t align_up(size_t value, size_t alignment) {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

int object_writer_build_elf(ObjectAssembler *assembler, int fd, unsigned int machine) {
    static unsigned char file[OBJECT_WRITER_MAX_OUTPUT];
    static unsigned char strtab[OBJECT_WRITER_MAX_SYMBOLS * COMPILER_IR_NAME_CAPACITY + 1];
    static unsigned char shstrtab[OBJECT_WRITER_MAX_SECTIONS * (2 * COMPILER_IR_NAME_CAPACITY + 32) + 64];
    static unsigned char symtab[(OBJECT_WRITER_MAX_SYMBOLS + 1) * ELF64_SYMBOL_SIZE];
    size_t file_size = 64;
    size_t strtab_size = 1;
    size_t shstrtab_size = 1;
    size_t symtab_size = ELF64_SYMBOL_SIZE;
    size_t symtab_offset;
    size_t strtab_offset;
    size_t shstrtab_offset;
    size_t shoff;
    uint32_t sh_name_symtab;
    uint32_t sh_name_strtab;
    uint32_t sh_name_shstrtab;
    size_t i;
    unsigned int sym_index = 1U;
    unsigned int local_symbol_count = 1U;
    unsigned int pass;
    unsigned int sym_section = assembler->fragment_count + 1;

    file[0] = 0U;
    strtab[0] = 0U;
    shstrtab[0] = 0U;

    if (add_string(shstrtab, &shstrtab_size, sizeof(shstrtab), ".symtab", &sh_name_symtab) != 0) {
        set_error(assembler->writer, "failed to build ELF string tables");
        return -1;
    }
    if (add_string(shstrtab, &shstrtab_size, sizeof(shstrtab), ".strtab", &sh_name_strtab) != 0) {
        set_error(assembler->writer, "failed to build ELF string tables");
        return -1;
    }
    if (add_string(shstrtab, &shstrtab_size, sizeof(shstrtab), ".shstrtab", &sh_name_shstrtab) != 0) {
        set_error(assembler->writer, "failed to build ELF string tables");
        return -1;
    }

    if (machine == EM_X86_64 && resolve_fixups(assembler) != 0) {
        return -1;
    }

    for (i = 0; i < assembler->symbol_count; ++i) {
        if (add_string(strtab, &strtab_size, sizeof(strtab), assembler->symbols[i].name, &assembler->symbols[i].name_offset) != 0) {
            set_error(assembler->writer, "failed to build symbol string table");
            return -1;
        }
    }

    for (unsigned int kind = 1; kind <= 3; ++kind) {
        if (!assembler->active[kind]) continue;
        ObjectFragment *f = &assembler->fragments[assembler->active[kind]];
        f->size = current_section_size(assembler, f->kind) - f->start;
    }
    for (i = 0; i < assembler->reloc_count; ++i) {
        unsigned int index = assembler->relocs[i].fragment;
        if (!index || index > assembler->fragment_count) goto invalid;
        if (!assembler->fragments[index].reloc_count++) ++sym_section;
    }
    /* Reserve section headers up front. Relocations can then be scattered
       directly into their destination tables in a single linear pass. */
    unsigned int section_count = sym_section + 3;
    shoff = file_size;
    file_size += section_count * ELF64_SECTION_HEADER_SIZE;
    rt_memset(file, 0, file_size);
    unsigned int next_rela = assembler->fragment_count + 1;
    for (i = 1; i <= assembler->fragment_count; ++i) {
        ObjectFragment *f = &assembler->fragments[i];
        int bss = f->kind == OBJECT_SECTION_BSS;
        uint32_t name;
        uint64_t flags = SHF_ALLOC;
        if (f->kind == OBJECT_SECTION_TEXT) flags |= SHF_EXECINSTR;
        else if (!starts_with(f->name, ".rodata")) flags |= SHF_WRITE;
        if (add_string(shstrtab, &shstrtab_size, sizeof(shstrtab), f->name, &name)) goto invalid;
        size_t start = align_up(file_size, f->align);
        if (start > sizeof(file)) goto invalid;
        while (file_size < start) file[file_size++] = 0;
        write_section_header(file + shoff + i * ELF64_SECTION_HEADER_SIZE, name,
                             bss ? SHT_NOBITS : SHT_PROGBITS, flags, start, f->size, 0, 0, f->align, 0);
        const unsigned char *bytes = f->kind == OBJECT_SECTION_TEXT ? assembler->text : assembler->data;
        if (!bss && append_bytes(file, &file_size, sizeof(file), bytes + f->start, f->size)) goto invalid;
        if (f->reloc_count) {
            char rela[COMPILER_IR_NAME_CAPACITY + 18] = ".rela";
            rt_copy_string(rela + 5, sizeof(rela) - 5, f->name);
            if (add_string(shstrtab, &shstrtab_size, sizeof(shstrtab), rela, &name)) goto invalid;
            f->reloc_offset = align_up(file_size, 8);
            if (f->reloc_offset > sizeof(file) || f->reloc_count * 24 > sizeof(file) - f->reloc_offset) goto invalid;
            while (file_size < f->reloc_offset) file[file_size++] = 0;
            write_section_header(file + shoff + next_rela++ * ELF64_SECTION_HEADER_SIZE, name,
                                 SHT_RELA, 0, file_size, f->reloc_count * 24, sym_section, (uint32_t)i, 8, 24);
            file_size += f->reloc_count * 24;
        }
    }

    for (pass = 0; pass < 2U; ++pass) {
        int want_global = pass != 0U;
        unsigned int binding = want_global ? STB_GLOBAL : STB_LOCAL;

        for (i = 0; i < assembler->symbol_count; ++i) {
            ObjectSymbol *symbol = &assembler->symbols[i];

            if (!symbol->defined) symbol->global = 1;
            if (symbol->global != want_global) {
                continue;
            }

            symbol->sym_index = sym_index;
            sym_index += 1U;
            if (!want_global) {
                local_symbol_count += 1U;
            }
            write_symbol_entry(symtab + symtab_size, symbol, binding);
            if (symbol->defined) {
                if (!symbol->fragment || symbol->fragment > assembler->fragment_count) goto invalid;
                ObjectFragment *f = &assembler->fragments[symbol->fragment];
                if (symbol->offset < f->start || symbol->offset - f->start > f->size) goto invalid;
                write_u16_le(symtab + symtab_size + 6, (uint16_t)symbol->fragment);
                write_u64_le(symtab + symtab_size + 8, symbol->offset - f->start);
            }
            symtab_size += ELF64_SYMBOL_SIZE;
        }
    }

    for (i = 0; i < assembler->reloc_count; ++i) {
        int symbol_index = object_writer_find_symbol(assembler, assembler->relocs[i].name);
        if (symbol_index < 0) {
            set_error(assembler->writer, "relocation refers to unknown symbol");
            return -1;
        }

        ObjectRelocation *r = &assembler->relocs[i];
        ObjectFragment *f = &assembler->fragments[r->fragment];
        if (r->offset < f->start || r->offset - f->start >= f->size) goto invalid;
        unsigned char *rela = file + f->reloc_offset;
        write_u64_le(rela, r->offset - f->start);
        write_u64_le(rela + 8, ((uint64_t)assembler->symbols[symbol_index].sym_index << 32U) | r->type);
        write_i64_le(rela + 16, r->addend);
        f->reloc_offset += 24;
    }

    symtab_offset = align_up(file_size, 8U);
    if (symtab_offset > sizeof(file)) goto invalid;
    while (file_size < symtab_offset) file[file_size++] = 0U;
    if (append_bytes(file, &file_size, sizeof(file), symtab, symtab_size) != 0) {
        set_error(assembler->writer, "ELF symbol table exceeded object writer capacity");
        return -1;
    }

    strtab_offset = file_size;
    if (append_bytes(file, &file_size, sizeof(file), strtab, strtab_size) != 0) {
        set_error(assembler->writer, "ELF string table exceeded object writer capacity");
        return -1;
    }

    shstrtab_offset = file_size;
    if (append_bytes(file, &file_size, sizeof(file), shstrtab, shstrtab_size) != 0) {
        set_error(assembler->writer, "ELF section-string table exceeded object writer capacity");
        return -1;
    }

    /* ELF header */
    rt_memset(file, 0, 64U);
    file[0] = 0x7fU;
    file[1] = 'E';
    file[2] = 'L';
    file[3] = 'F';
    file[4] = ELFCLASS64;
    file[5] = ELFDATA2LSB;
    file[6] = EV_CURRENT;
    file[7] = 0U;
    write_u16_le(file + 16, ET_REL);
    write_u16_le(file + 18, (uint16_t)machine);
    write_u32_le(file + 20, EV_CURRENT);
    write_u64_le(file + 24, 0U);
    write_u64_le(file + 32, 0U);
    write_u64_le(file + 40, (uint64_t)shoff);
    write_u32_le(file + 48, 0U);
    write_u16_le(file + 52, 64U);
    write_u16_le(file + 54, 0U);
    write_u16_le(file + 56, 0U);
    write_u16_le(file + 58, 64U);
    write_u16_le(file + 60, (uint16_t)section_count);
    write_u16_le(file + 62, (uint16_t)(sym_section + 2));

    /* .symtab */
    write_section_header(
        file + shoff + (sym_section * ELF64_SECTION_HEADER_SIZE),
        sh_name_symtab,
        SHT_SYMTAB,
        0U,
        (uint64_t)symtab_offset,
        (uint64_t)symtab_size,
        sym_section + 1,
        local_symbol_count,
        8U,
        24U
    );

    /* .strtab */
    write_section_header(
        file + shoff + ((sym_section + 1) * ELF64_SECTION_HEADER_SIZE),
        sh_name_strtab,
        SHT_STRTAB,
        0U,
        (uint64_t)strtab_offset,
        (uint64_t)strtab_size,
        0U,
        0U,
        1U,
        0U
    );

    /* .shstrtab */
    write_section_header(
        file + shoff + ((sym_section + 2) * ELF64_SECTION_HEADER_SIZE),
        sh_name_shstrtab,
        SHT_STRTAB,
        0U,
        (uint64_t)shstrtab_offset,
        (uint64_t)shstrtab_size,
        0U,
        0U,
        1U,
        0U
    );

    return rt_write_all(fd, file, file_size);
invalid:
    set_error(assembler->writer, "invalid ELF fragment or object exceeds writer capacity");
    return -1;
}

void compiler_object_writer_init(CompilerObjectWriter *writer) {
    rt_memset(writer, 0, sizeof(*writer));
}

ObjectAssembler *object_writer_begin(CompilerObjectWriter *writer) {
    static ObjectAssembler a;
    writer->error_message[0] = '\0';
    a.writer = writer;
    a.text_size = a.data_size = a.bss_size = 0;
    a.symbol_count = a.label_count = a.fixup_count = a.reloc_count = 0;
    a.current_section = OBJECT_SECTION_NONE;
    a.fragment_count = 0;
    rt_memset(a.active, 0, sizeof(a.active));
    rt_memset(a.symbol_index, 0, sizeof(a.symbol_index));
    rt_memset(a.label_index, 0, sizeof(a.label_index));
    return &a;
}

static int emit_backend_assembly_to_temp(
    CompilerObjectWriter *writer,
    CompilerTarget target,
    const CompilerIr *ir,
    char *temp_path,
    size_t temp_path_size,
    int function_sections,
    int data_sections
) {
    CompilerBackend backend;
    int temp_fd;

    compiler_backend_init(&backend, target, function_sections, data_sections);
    temp_fd = platform_create_temp_file(temp_path, temp_path_size, "/tmp/newos-ncc-asm-", 0600U);
    if (temp_fd < 0) {
        set_error(writer, "failed to create temporary assembly file");
        return -1;
    }

    if (compiler_backend_emit_assembly(&backend, ir, temp_fd) != 0) {
        (void)platform_close(temp_fd);
        (void)platform_remove_file(temp_path);
        set_error(writer, compiler_backend_error_message(&backend));
        return -1;
    }

    if (platform_close(temp_fd) != 0) {
        (void)platform_remove_file(temp_path);
        set_error(writer, "failed to close temporary assembly file");
        return -1;
    }
    return 0;
}

static int write_external_elf_object(CompilerObjectWriter *writer, const char *asm_path, int fd) {
    char object_path[COMPILER_PATH_CAPACITY];
    unsigned char buffer[16384];
    char *argv[10];
    size_t argc = 0;
    if (compiler_target_default() == COMPILER_TARGET_LINUX_X86_64) {
        argv[argc++] = "cc";
    } else {
        argv[argc++] = "clang";
        argv[argc++] = "-target";
        argv[argc++] = (char *)compiler_target_get_info(COMPILER_TARGET_LINUX_X86_64)->clang_triple;
    }
    argv[argc++] = "-x";
    argv[argc++] = "assembler";
    argv[argc++] = "-c";
    argv[argc++] = (char *)asm_path;
    argv[argc++] = "-o";
    argv[argc++] = object_path;
    argv[argc] = 0;
    int object_fd;
    int pid;
    int exit_status = 0;
    long bytes_read;

    object_fd = platform_create_temp_file(object_path, sizeof(object_path), "/tmp/newos-ncc-obj-", 0600U);
    if (object_fd < 0) {
        set_error(writer, "failed to create temporary ELF object file");
        return -1;
    }
    (void)platform_close(object_fd);

    if (platform_spawn_process(argv, -1, -1, 0, 0, 0, &pid) != 0) {
        (void)platform_remove_file(object_path);
        set_error(writer, "failed to invoke system assembler for ELF object emission");
        return -1;
    }
    if (platform_wait_process(pid, &exit_status) != 0) {
        (void)platform_remove_file(object_path);
        set_error(writer, "failed while waiting for ELF object emission");
        return -1;
    }
    if (exit_status != 0) {
        (void)platform_remove_file(object_path);
        set_error(writer, "system assembler could not assemble x86_64 output");
        return -1;
    }

    object_fd = platform_open_read(object_path);
    if (object_fd < 0) {
        (void)platform_remove_file(object_path);
        set_error(writer, "failed to read generated ELF object");
        return -1;
    }
    while ((bytes_read = platform_read(object_fd, buffer, sizeof(buffer))) > 0) {
        if (rt_write_all(fd, buffer, (size_t)bytes_read) != 0) {
            (void)platform_close(object_fd);
            (void)platform_remove_file(object_path);
            set_error(writer, "failed while writing ELF object output");
            return -1;
        }
    }
    (void)platform_close(object_fd);
    (void)platform_remove_file(object_path);
    if (bytes_read < 0) {
        set_error(writer, "failed while reading generated ELF object");
        return -1;
    }

    return 0;
}

int compiler_object_write_elf64_x86_64(CompilerObjectWriter *writer, const CompilerIr *ir, int fd, int function_sections, int data_sections) {
    ObjectAssembler *assembler = object_writer_begin(writer);
    char temp_path[COMPILER_PATH_CAPACITY];
    char internal_error[COMPILER_ERROR_CAPACITY];
    CompilerBackend backend;
    compiler_backend_init(&backend, COMPILER_TARGET_LINUX_X86_64, function_sections, data_sections);
    backend.object_line = x86_line;
    backend.object_context = assembler;
    if (!compiler_backend_emit_assembly(&backend, ir, -1)) {
        int status = object_writer_build_elf(assembler, fd, EM_X86_64);
        if (status && !writer->error_message[0]) set_error(writer, "failed to write x86-64 object");
        return status;
    }
    if (!writer->error_message[0]) {
        set_error(writer, compiler_backend_error_message(&backend));
        return -1;
    }
    if (writer->strict_integrated) return -1;
    rt_copy_string(internal_error, sizeof(internal_error), writer->error_message);
    if (emit_backend_assembly_to_temp(writer, COMPILER_TARGET_LINUX_X86_64, ir, temp_path,
                                      sizeof(temp_path), function_sections, data_sections)) return -1;
    if (writer->external_assemblies) ++*writer->external_assemblies;
    int status = write_external_elf_object(writer, temp_path, fd);
    (void)platform_remove_file(temp_path);
    if (status) set_error(writer, internal_error);
    return status;
}

int object_writer_lines(const CompilerSource *source, int (*emit)(void *, const char *), void *context) {
    char line[COMPILER_IR_LINE_CAPACITY];
    for (size_t pos = 0; pos < source->size;) {
        size_t n = 0;
        while (pos < source->size && source->data[pos] != '\n') {
            if (n + 1 >= sizeof(line)) return -1;
            line[n++] = source->data[pos++];
        }
        ++pos;
        while (n && rt_is_space(line[n-1])) --n;
        line[n] = '\0';
        if (n && emit(context, line)) return -1;
    }
    return 0;
}

int compiler_object_assemble(CompilerObjectWriter *writer, CompilerTarget target, const CompilerSource *source, int fd) {
    if (target != COMPILER_TARGET_LINUX_X86_64) return object_writer_assemble_arm64(writer, target, source, fd);
    ObjectAssembler *assembler = object_writer_begin(writer);
    if (object_writer_section(assembler, ".text", OBJECT_SECTION_TEXT) ||
        object_writer_lines(source, x86_line, assembler)) {
        if (!writer->error_message[0]) set_error(writer, "invalid x86-64 assembly input");
        return -1;
    }
    return object_writer_build_elf(assembler, fd, EM_X86_64);
}

int compiler_object_write_macho64_aarch64(CompilerObjectWriter *writer, const CompilerIr *ir, int fd, int function_sections, int data_sections) {
    return object_writer_arm64(writer, COMPILER_TARGET_MACOS_AARCH64, ir, fd, function_sections, data_sections);
}

int compiler_object_write_target(CompilerObjectWriter *writer, CompilerTarget target, const CompilerIr *ir, int fd, int function_sections, int data_sections) {
    const CompilerTargetInfo *info = compiler_target_get_info(target);

    if (info == 0) {
        set_error(writer, "unknown compilation target");
        return -1;
    }

    if (info->object_format == COMPILER_OBJECT_FORMAT_ELF64 && !info->is_aarch64) {
        return compiler_object_write_elf64_x86_64(writer, ir, fd, function_sections, data_sections);
    }
    if (info->object_format == COMPILER_OBJECT_FORMAT_MACHO64 && info->is_aarch64) {
        return compiler_object_write_macho64_aarch64(writer, ir, fd, function_sections, data_sections);
    }

    if (target == COMPILER_TARGET_LINUX_AARCH64)
        return object_writer_arm64(writer, target, ir, fd, function_sections, data_sections);
    set_error(writer, "object emission is not implemented yet for this target");
    return -1;
}

const char *compiler_object_writer_error_message(const CompilerObjectWriter *writer) {
    return writer->error_message;
}
