#ifndef NEWOS_COMPILER_SEMANTIC_H
#define NEWOS_COMPILER_SEMANTIC_H

#include <stddef.h>

#include "compiler.h"

#define COMPILER_MAX_SYMBOLS 2048
#define COMPILER_MAX_SCOPES 128
#define COMPILER_SYMBOL_NAME_CAPACITY 64

typedef enum {
    COMPILER_BASE_UNKNOWN = 0,
    COMPILER_BASE_VOID,
    COMPILER_BASE_CHAR,
    COMPILER_BASE_INT,
    COMPILER_BASE_STRUCT,
    COMPILER_BASE_UNION,
    COMPILER_BASE_ENUM,
    COMPILER_BASE_DOUBLE
} CompilerBaseType;

typedef struct {
    CompilerBaseType base;
    int pointer_depth;
    int is_function;
    int is_array;
    int pointer_to_array;
    int is_unsigned;
    int is_volatile;
    int is_bool;
    const char *signature;
    unsigned long long array_length;
    unsigned long long array_inner_length;
    unsigned long long array_stride;
    unsigned int scalar_bytes;
    unsigned short aggregate_layout_id;
    char aggregate_name[COMPILER_SYMBOL_NAME_CAPACITY];
} CompilerType;

typedef enum {
    COMPILER_SYMBOL_OBJECT = 0,
    COMPILER_SYMBOL_FUNCTION,
    COMPILER_SYMBOL_TYPEDEF,
    COMPILER_SYMBOL_ENUM_CONSTANT
} CompilerSymbolKind;

typedef struct {
    char name[COMPILER_SYMBOL_NAME_CAPACITY];
    CompilerSymbolKind kind;
    CompilerType type;
    size_t scope_level;
    unsigned int previous;
    int defined;
    long long constant_value;
    int has_constant_value;
} CompilerSymbol;

typedef struct {
    CompilerSymbol symbols[COMPILER_MAX_SYMBOLS];
    unsigned int buckets[COMPILER_MAX_SYMBOLS];
    size_t symbol_count;
    size_t scope_markers[COMPILER_MAX_SCOPES];
    size_t scope_count;
    CompilerType current_function_type;
    int in_function;
    char error_message[COMPILER_ERROR_CAPACITY];
} CompilerSemantic;

void compiler_type_init(CompilerType *type);
void compiler_semantic_init(CompilerSemantic *semantic);
int compiler_semantic_enter_scope(CompilerSemantic *semantic);
void compiler_semantic_exit_scope(CompilerSemantic *semantic);
int compiler_semantic_declare(
    CompilerSemantic *semantic,
    const char *name,
    CompilerSymbolKind kind,
    const CompilerType *type,
    int is_definition
);
int compiler_semantic_declare_constant(CompilerSemantic *semantic, const char *name, long long value);
int compiler_semantic_use_identifier(CompilerSemantic *semantic, const char *name, int as_function_call);
int compiler_semantic_lookup_constant(const CompilerSemantic *semantic, const char *name, long long *value_out);
int compiler_semantic_lookup_symbol_type(const CompilerSemantic *semantic, const char *name, CompilerType *type_out);
int compiler_semantic_update_symbol_type(CompilerSemantic *semantic, const char *name, const CompilerType *type);
int compiler_semantic_lookup_typedef(const CompilerSemantic *semantic, const char *name, CompilerType *type_out);
void compiler_semantic_begin_function(CompilerSemantic *semantic, const CompilerType *type);
void compiler_semantic_end_function(CompilerSemantic *semantic);
int compiler_semantic_check_return(CompilerSemantic *semantic, int has_value);
const char *compiler_semantic_error_message(const CompilerSemantic *semantic);

#endif
