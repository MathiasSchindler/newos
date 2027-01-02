#ifndef NEWOS_COMPILER_BACKEND_ARM64_H
#define NEWOS_COMPILER_BACKEND_ARM64_H

#include "backend_internal.h"

enum { ARM_NO_REG = -1, ARM_SP = 31, ARM_ZR = 31 };
typedef enum {
    A64_ADD, A64_SUB, A64_AND, A64_ORR, A64_EOR, A64_MUL, A64_UDIV, A64_SDIV,
    A64_LSL, A64_LSR, A64_ASR, A64_UMULH, A64_UMULL, A64_MADD, A64_MSUB,
    A64_CMP, A64_MOV, A64_NEG, A64_MVN, A64_SXTB, A64_SXTH, A64_SXTW,
    A64_UXTB, A64_UXTH, A64_UXTW, A64_CSET, A64_CINC,
    A64_ADDS, A64_ADC, A64_SUBS, A64_SBC, A64_SBCS, A64_NEGS, A64_NGC, A64_ROR,
    A64_SMULL, A64_SMULH
} ArmOp;

typedef enum {
    A64_FADD, A64_FSUB, A64_FMUL, A64_FDIV, A64_FCMP,
    A64_TO_DOUBLE, A64_FROM_DOUBLE, A64_SCVTF, A64_UCVTF, A64_FCVTZS, A64_FCVTZU
} ArmFloatOp;

typedef enum { A64_LDAR, A64_STLR, A64_LDAXR, A64_STLXR } ArmAtomicOp;

typedef enum {
    A64_EQ, A64_NE, A64_HS, A64_LO, A64_MI, A64_PL, A64_VS, A64_VC,
    A64_HI, A64_LS, A64_GE, A64_LT, A64_GT, A64_LE, A64_ALWAYS
} ArmCondition;

typedef enum { A64_OFFSET, A64_PRE_INDEX, A64_POST_INDEX } ArmAddressMode;

typedef enum {
    V_ADD, V_SUB, V_EOR, V_CMEQ, V_CMEQ_B, V_CMHI, V_CMHI_B, V_UMULL, V_UMULL2,
    V_UZP2, V_MLS, V_USHR, V_USHR_B, V_UADDLP, V_UADALP, V_ADDV, V_FMOV,
    V_MOVI, V_DUP, V_DUP_B, V_LDR, V_STR,
    V_AND, V_ORR, V_BIC, V_CMHS, V_TEST, V_SHL, V_ADD_B, V_SUB_B, V_ADD_D,
    V_NOT, V_DUP_H, V_PADAL, V_PADAL_D, V_SUM_H, V_MAX, V_ADDP_D, V_SHRN,
    V_SLI, V_EXT, V_LANE, V_LD3, V_LD4, V_ST3, V_ST4, V_TBL2, V_TBL4, V_TBX4,
    V_RBIT, V_CLZ, V_UADDLP_S, V_LDUR, V_STUR, V_CLZ_W, V_REV, V_COUNT
} ArmVectorOp;

typedef struct { char name[7], dst[5], src[5]; unsigned bits; } ArmVectorForm;
extern const ArmVectorForm arm_vector_forms[];
int arm_vector(BackendState *s, ArmVectorOp op, unsigned d, unsigned n, unsigned operand);
int arm_neon_statement(BackendState *s, const IrInstruction *op);
int arm_neon_scalar(ExprParser *p);
int arm_neon_type(const char *type);
int arm_neon_value(ExprParser *p, int reg);
int arm_neon_reduction(ExprParser *p, const char *name);
int arm_first_hit(BackendState *s, unsigned reg);
int arm_scan_loop(BackendState *s, size_t first, size_t latch, const char *test);
int arm_register(const char *name);
void arm_forget_values(BackendState *s);
int arm_local_access(BackendState *s, int store, int access, int reg, const BackendLocal *local);
int arm_allocate_function(BackendState *s, BackendFunctionName *fn, size_t start, size_t end);
int arm_condition(const char *name);
int arm_binary_opcode(const char *name);

/* Shared with the explicit assembly reader; zero denotes an invalid encoding. */
unsigned arm_encode_regs(ArmOp op, int wide, unsigned d, unsigned n, unsigned m, unsigned extra);
unsigned arm_encode_immediate(ArmOp op, int wide, unsigned d, unsigned n, unsigned long long value);
unsigned arm_memory_opcode(int store, int access);
unsigned arm_encode_pair(int store, unsigned first, unsigned second, unsigned base, int offset, ArmAddressMode mode, int vector);
unsigned arm_encode_vector(ArmVectorOp op, unsigned d, unsigned n, unsigned operand);

/* Registers are in assembly order, including CMP's two inputs. The final
   register-form operand is a shift, accumulator, condition, or zero. */
int arm_regs(BackendState *s, ArmOp op, int wide, int d, int n, int m, unsigned extra);
int arm_immediate(BackendState *s, ArmOp op, int wide, int d, int n, unsigned value);
int arm_constant(BackendState *s, int d, unsigned long long value);
/* Negative access widths sign-extend loads. Use ARM_NO_REG for a byte offset
   rather than a register scaled by the access width. */
int arm_memory(BackendState *s, int store, int access, int d, int base, int index, unsigned offset);
int arm_pair(BackendState *s, int store, int first, int second, int base, int offset, ArmAddressMode mode);
int arm_bulk(BackendState *s, int bytes, int dst, int src);
int arm_frame_store(BackendState *s, int src, int offset);
int arm_frame_access(BackendState *s, int store, int access, int reg, int offset);
int arm_save_operand(BackendState *s, int reg);
int arm_take_operand(BackendState *s, int scratch);
int arm_load_cursor(ExprParser *p);
int arm_cached_access(ExprParser *p, const char *name, int *address_width);
int arm_push_argument(BackendState *s);
int arm_suspend_operands(BackendState *s);
int arm_resume_operands(BackendState *s, int depth);
unsigned arm_encode_unscaled(int store, int access, unsigned reg, unsigned base, int offset, ArmAddressMode mode);
int arm_float(BackendState *s, ArmFloatOp op, unsigned d, unsigned n, unsigned m);
int arm_atomic(BackendState *s, ArmAtomicOp op, int width);
int arm_fixed(BackendState *s, unsigned word, const char *assembly);
int arm_local_branch(BackendState *s, unsigned opcode, ArmFixup fixup, const char *label, const char *assembly);
int arm_branch(BackendState *s, ArmCondition cond, const char *label);
int arm_call(BackendState *s, const char *symbol);
int arm_global_address(BackendState *s, int d, const char *symbol, int indirect);

#endif
