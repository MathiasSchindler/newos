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

typedef struct {
    char name[COMPILER_IR_NAME_CAPACITY];
    IrInteger integer;
} IrTrackedValue;

typedef struct {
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
int ir_evaluate_constant_expression(const char *expr, const IrOptimizerState *state, long long *value_out);

#endif