#ifndef AWK_IMPL_H
#define AWK_IMPL_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define AWK_PROGRAM_CAPACITY (32U * 1024U)
#define AWK_MAX_TEXT 1024
#define AWK_MAX_VARIABLES 64
#define AWK_MAX_DEPTH 64

typedef enum { AWK_CLAUSE_MAIN, AWK_CLAUSE_BEGIN, AWK_CLAUSE_END } AwkClauseKind;
typedef struct {
    const char *data;
    size_t length;
} AwkText;

enum { UNSET, STRING, INPUT, NUMBER };
typedef struct {
    AwkText text;
    double number;
    int kind;
} AwkValue;

typedef struct {
    const char *name;
    ToolByteBuffer storage;
    AwkValue value;
} AwkVariable;

/* Single-character operators use their ASCII codes. */
enum {
    LITERAL = 256, CONSTANT, EXACT_INTEGER, VARIABLE, RECORD, FIELD, LAST_FIELD, INDIRECT,
    NR, FNR, NF, ARGC, FILENAME, FS, OFS, RS, ORS,
    LENGTH, INTEGER, NEGATE, POSITIVE, PRE_INC, PRE_DEC, POST_INC, POST_DEC,
    CONCAT, EQ, NE, LE, GE, AND, OR, MATCH, NOT_MATCH,
    ADD_ASSIGN, SUB_ASSIGN, MUL_ASSIGN, DIV_ASSIGN, MOD_ASSIGN
};
typedef struct AwkExpression AwkExpression;
struct AwkExpression {
    int op;
    unsigned int depth;
    AwkExpression *next, *left, *right, *other;
    union {
        double number;
        unsigned long long field;
        AwkText literal;
        AwkVariable *variable;
        ToolRegexPattern *pattern;
        const char *name;
    };
};

enum { PRINT, PRINTF, EXPR, IF, LOOP, BREAK, CONTINUE, NEXT, EXIT };
typedef struct AwkFormat AwkFormat;
struct AwkFormat {
    AwkText text;
    ToolFormat field;
    AwkFormat *next;
};

typedef struct AwkStatement AwkStatement;
struct AwkStatement {
    int kind;
    AwkExpression *expr, *init, *step;
    AwkFormat *format;
    AwkStatement *body, *otherwise, *next;
};
typedef struct AwkClause AwkClause;
struct AwkClause {
    AwkExpression *condition;
    AwkStatement *body;
    AwkClause *next;
};

typedef struct {
    AwkClause *clauses[3];
    const AwkStatement *simple_print;
    unsigned long long max_field;
    int needs_nf;
} AwkProgram;

typedef struct {
    ToolByteBuffer fs, ofs, rs, ors;
    ToolRegexPattern field_pattern;
    const char *filename;
    unsigned long long argc, nr, fnr;
    ToolByteBuffer input, scratch;
    AwkText record, last_field;
    ToolArray fields;
    size_t nf;
    const AwkProgram *pending_fields;
    AwkVariable variables[AWK_MAX_VARIABLES];
    size_t variable_count;
    RtArena program, temporary;
    int flow, exiting, status;
    const char *error;
    ToolOutputBuffer output;
} AwkState;

int parse_program(const char *text, AwkProgram *program, AwkState *state);
int awk_format_part(const char **cursor, AwkFormat *part);
int init_state(AwkState *state);
void free_state(AwkState *state);
int execute_clauses(const AwkProgram *program, AwkClauseKind kind, AwkState *state);
int awk_stream(int fd, const AwkProgram *program, AwkState *state);
AwkVariable *awk_variable(AwkState *state, const char *name);
int awk_assign_variable(AwkState *state, const char *name, AwkText value);

#endif
