/*
 * awk_impl.h - internal shared types and declarations for the awk tool.
 *
 * Included by awk.c, awk_parse.c, and awk_exec.c only.
 */

#ifndef AWK_IMPL_H
#define AWK_IMPL_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define AWK_PROGRAM_CAPACITY (32U * 1024U)
#define AWK_MAX_CLAUSES 16
#define AWK_MAX_STATEMENTS 16
#define AWK_MAX_EXPRESSIONS 16
#define AWK_MAX_TEXT 1024
#define AWK_MAX_VARIABLES 64

typedef enum {
    AWK_CLAUSE_MAIN = 0,
    AWK_CLAUSE_BEGIN = 1,
    AWK_CLAUSE_END = 2
} AwkClauseKind;

typedef enum {
    AWK_PATTERN_NONE = 0,
    AWK_PATTERN_REGEX = 1,
    AWK_PATTERN_NR = 2,
    AWK_PATTERN_NF = 3,
    AWK_PATTERN_EXPR_REGEX = 4,
    AWK_PATTERN_FNR = 5
} AwkPatternType;

typedef enum {
    AWK_COMPARE_EQ = 0,
    AWK_COMPARE_NE = 1,
    AWK_COMPARE_LT = 2,
    AWK_COMPARE_LE = 3,
    AWK_COMPARE_GT = 4,
    AWK_COMPARE_GE = 5
} AwkCompareOp;

typedef enum {
    AWK_EXPR_WHOLE_LINE = 0,
    AWK_EXPR_FIELD = 1,
    AWK_EXPR_NR = 2,
    AWK_EXPR_NF = 3,
    AWK_EXPR_FS = 4,
    AWK_EXPR_OFS = 5,
    AWK_EXPR_STRING = 6,
    AWK_EXPR_NUMBER = 7,
    AWK_EXPR_FNR = 8,
    AWK_EXPR_FILENAME = 9,
    AWK_EXPR_RS = 10,
    AWK_EXPR_ORS = 11,
    AWK_EXPR_VARIABLE = 12,
    AWK_EXPR_ARGC = 13,
    AWK_EXPR_LAST_FIELD
} AwkExprType;

typedef enum {
    AWK_STATEMENT_PRINT = 0,
    AWK_STATEMENT_PRINTF = 1,
    AWK_STATEMENT_ASSIGN = 2
} AwkStatementKind;

typedef struct {
    AwkExprType type;
    union {
        unsigned long long number;
        const char *text;
    };
} AwkExpression;

typedef struct {
    size_t expression_count;
    AwkExpression expressions[AWK_MAX_EXPRESSIONS];
    AwkStatementKind kind;
    const char *variable_name;
} AwkStatement;

typedef struct {
    AwkClauseKind kind;
    AwkPatternType pattern_type;
    AwkCompareOp compare_op;
    unsigned long long compare_value;
    int match_negated;
    ToolRegexPattern pattern;
    AwkExpression match_expression;
    size_t statement_count;
    AwkStatement statements[AWK_MAX_STATEMENTS];
} AwkClause;

typedef struct {
    size_t clause_count;
    AwkClause clauses[AWK_MAX_CLAUSES];
    size_t strings_used;
    char strings[AWK_PROGRAM_CAPACITY];
    unsigned long long max_field;
    int needs_nf;
    int reads_input;
} AwkProgram;

typedef struct {
    const char *data;
    size_t length;
} AwkText;

typedef struct {
    char *name;
    ToolByteBuffer value;
    int numeric;
} AwkVariable;

typedef struct {
    ToolByteBuffer fs, ofs, rs, ors;
    ToolRegexPattern field_pattern;
    const char *filename;
    unsigned long long argc;
    unsigned long long nr, fnr;
    ToolByteBuffer line;
    ToolArray fields;
    AwkText last_field;
    size_t nf;
    ToolByteBuffer scratch;
    AwkVariable variables[AWK_MAX_VARIABLES];
    size_t variable_count;
    ToolOutputBuffer output;
} AwkState;

/* ── awk_parse.c ── */
int parse_program(const char *program_text, AwkProgram *program);

/* ── awk_exec.c ── */
int init_state(AwkState *state);
void free_state(AwkState *state);
int execute_clauses(const AwkProgram *program, AwkClauseKind kind, AwkState *state);
int awk_stream(int fd, const AwkProgram *program, AwkState *state);
int awk_assign_variable(AwkState *state, const char *name, AwkText value, int numeric);

#endif /* AWK_IMPL_H */
