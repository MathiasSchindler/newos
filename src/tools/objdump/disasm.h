#ifndef NEWOS_OBJDUMP_DISASM_H
#define NEWOS_OBJDUMP_DISASM_H

#include "runtime.h"
#include "tool_util.h"

typedef struct {
    const char *mnemonic;
    char operands[128];
    size_t used;
} Instruction;

static void operand(Instruction *ins, const char *s) {
    while (*s && ins->used < sizeof(ins->operands) - 1U) ins->operands[ins->used++] = *s++;
    ins->operands[ins->used] = '\0';
}

static void operand_uint(Instruction *ins, unsigned long long value) {
    char digits[24];
    rt_unsigned_to_string(value, digits, sizeof(digits));
    operand(ins, digits);
}

static void operand_hex(Instruction *ins, unsigned long long value) {
    char digits[17];
    tool_format_unsigned_base(value, 16U, 0, digits, sizeof(digits));
    operand(ins, "0x");
    operand(ins, digits);
}

static long long sign_extend(unsigned int value, unsigned int bits) {
    unsigned int sign = 1U << (bits - 1U);
    return (long long)(value ^ sign) - sign;
}

/* Decode the file's ISA, independent of the host building objdump. */
#include "../../arch/aarch64/disasm.h"
#include "../../arch/x86_64/disasm.h"

static size_t decode_instruction(Instruction *ins, int arm64, const unsigned char *bytes,
                                 size_t available, unsigned long long address) {
    ins->mnemonic = 0;
    ins->used = 0U;
    ins->operands[0] = '\0';
    if (arm64 && available >= 4U) {
        unsigned int word = tool_read_u32_le(bytes);
        if (!decode_aarch64(ins, word, address)) {
            ins->used = 0U;
            ins->mnemonic = ".inst";
            operand_hex(ins, word);
        }
        return 4U;
    }
    if (!arm64) {
        size_t size = decode_x86_64(ins, bytes, available > 15U ? 15U : available, address);
        if (size) return size;
    }
    ins->used = 0U;
    ins->mnemonic = ".byte";
    operand_hex(ins, bytes[0]);
    return 1U;
}

#endif
