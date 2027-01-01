#ifndef NEWOS_COMPILER_IR_INTERNAL_H
#define NEWOS_COMPILER_IR_INTERNAL_H

#include "ir.h"
#include "runtime.h"

#define COMPILER_IR_TRACKED_VALUE_CAPACITY 256
#define COMPILER_IR_INITIAL_LINE_CAPACITY 1024U

/* All targets are LP64. Narrow objects promote to int before arithmetic. */
typedef enum {
    IR_INT, IR_UINT, IR_LONG, IR_ULONG
} IrIntegerType;

typedef struct {
    long long value;
    IrIntegerType type;
} IrInteger;

typedef enum {
    IR_OTHER, IR_BOUNDARY, IR_ENTER, IR_EXIT, IR_DECL, IR_STORE, IR_EVAL,
    IR_RETURN, IR_BRANCH, IR_JUMP, IR_LABEL
} IrOpcode;

typedef enum {
    IR_LOCAL, IR_PARAM, IR_STATIC_LOCAL, IR_GLOBAL, IR_STATIC, IR_EXTERN
} IrStorage;

typedef enum {
    IR_UNKNOWN, IR_I8, IR_U8, IR_I16, IR_U16, IR_I32, IR_U32, IR_I64, IR_U64,
    IR_POINTER, IR_F64, IR_OBJECT
} IrScalar;

typedef enum {
    EXPR_TOKEN_EOF = 0, EXPR_TOKEN_IDENTIFIER, EXPR_TOKEN_NUMBER, EXPR_TOKEN_CHAR,
    EXPR_TOKEN_STRING, EXPR_TOKEN_PUNCT, EXPR_TOKEN_INVALID
} ExprTokenKind;

typedef struct {
    const char *text;
    size_t text_length;
    long long number_value;
    ExprTokenKind kind;
    int number_is_unsigned;
    int number_is_floating;
} ExprToken;

typedef struct IrOperand {
    ExprToken token;
    const char *end;
    struct IrOperand *next;
    struct IrOperand *match;
    const char *type;
    IrScalar scalar;
    int precedence;
    const struct IrInstruction *declaration;
    struct IrOperand *next_call;
} IrOperand;

typedef struct {
    IrOperand *first;
    IrOperand *stop;
} IrRange;

typedef struct {
    size_t declaration;
    size_t last;
    unsigned int uses;
    unsigned int stores;
    int used;
    int modified;
    int address_taken;
    int complex_update;
    int before_store;
    int shadowed;
} IrUsage;

typedef struct {
    const char *name;
    size_t function;
    size_t incoming;
    size_t position;
} IrTarget;

typedef struct IrInstruction {
    IrOpcode op;
    IrScalar scalar;
    IrStorage storage;
    int function;
    const char *name;
    const char *expression;
    IrTarget *target;
    const struct IrInstruction *previous;
    const struct IrInstruction *constant_target;
    const char *type;
    IrOperand *operands;
    IrOperand *calls;
    int indirect_call;
    IrUsage *usage;
    const char *line;
} IrInstruction;

IrOperand *ir_expression_operands(RtArena *arena, const char *expr);
int ir_value_precedence(const char *op);

typedef struct {
    char name[COMPILER_IR_NAME_CAPACITY];
    IrInteger integer;
} IrTrackedValue;

typedef struct {
    CompilerIr *ir;
    unsigned simplify_depth;
    IrTrackedValue *global_constants;
    size_t global_constant_count;
    IrTrackedValue *local_values;
    size_t local_value_count;
    const struct IrInstruction *declarations;
    unsigned int disabled;
} IrOptimizerState;

typedef enum {
    IR_CONST_TOKEN_EOF = 0,
    IR_CONST_TOKEN_IDENTIFIER,
    IR_CONST_TOKEN_NUMBER,
    IR_CONST_TOKEN_CHAR,
    IR_CONST_TOKEN_PUNCT,
    IR_CONST_TOKEN_INVALID
} IrConstTokenKind;

typedef struct {
    IrConstTokenKind kind;
    char text[COMPILER_IR_NAME_CAPACITY];
    IrInteger integer;
} IrConstToken;

typedef struct {
    const char *cursor;
    const IrOperand *operand;
    IrConstToken current;
    const IrOptimizerState *state;
} IrConstParser;

int ir_text_equals(const char *lhs, const char *rhs);
int ir_starts_with(const char *text, const char *prefix);
const char *ir_skip_spaces(const char *text);
int ir_is_identifier_char(char ch);
int ir_find_top_level_conditional(const char *expr, const char **question_out, const char **colon_out);
void ir_const_next(IrConstParser *parser);
int ir_lookup_value(const IrOptimizerState *state, const char *name, IrInteger *value_out);
int ir_apply_binary_op(const char *op, IrInteger lhs, IrInteger rhs, IrInteger *value_out);
IrInteger ir_select_integer(long long condition, IrInteger yes, IrInteger no);
IrInteger ir_integer_cast(IrInteger value, IrIntegerType type);
int ir_evaluate_integer(const char *expr, const IrOptimizerState *state, IrInteger *value_out);
int ir_evaluate_operands(const IrOperand *first, const IrOptimizerState *state, IrInteger *value_out);
int ir_evaluate_constant_expression(const char *expr, const IrOptimizerState *state, long long *value_out);

#endif