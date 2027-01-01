#include "semantic.h"

#include "runtime.h"

static int names_equal(const char *lhs, const char *rhs) {
    return rt_strcmp(lhs, rhs) == 0;
}

static int types_are_compatible(const CompilerType *lhs, const CompilerType *rhs) {
    if (lhs->base == COMPILER_BASE_UNKNOWN || rhs->base == COMPILER_BASE_UNKNOWN) {
        return 1;
    }

    return lhs->base == rhs->base &&
           lhs->is_bool == rhs->is_bool &&
           (!lhs->signature || !rhs->signature || names_equal(lhs->signature, rhs->signature)) &&
           lhs->pointer_depth == rhs->pointer_depth &&
           lhs->is_function == rhs->is_function &&
           lhs->is_array == rhs->is_array &&
           lhs->pointer_to_array == rhs->pointer_to_array &&
           lhs->is_unsigned == rhs->is_unsigned &&
           (lhs->scalar_bytes == 0U || rhs->scalar_bytes == 0U || lhs->scalar_bytes == rhs->scalar_bytes) &&
           ((lhs->aggregate_name[0] == '\0' || rhs->aggregate_name[0] == '\0') ||
            names_equal(lhs->aggregate_name, rhs->aggregate_name)) &&
           (lhs->array_length == 0ULL || rhs->array_length == 0ULL || lhs->array_length == rhs->array_length) &&
           (lhs->array_inner_length == 0ULL || rhs->array_inner_length == 0ULL || lhs->array_inner_length == rhs->array_inner_length) &&
           (lhs->array_stride == 0ULL || rhs->array_stride == 0ULL || lhs->array_stride == rhs->array_stride);
}

static int is_macro_like_name(const char *name) {
    size_t i = 0;
    int saw_alpha = 0;

    if (name == 0 || name[0] == '\0') {
        return 0;
    }

    while (name[i] != '\0') {
        char ch = name[i];

        if (ch >= 'a' && ch <= 'z') {
            return 0;
        }
        if ((ch >= 'A' && ch <= 'Z') || ch == '_') {
            saw_alpha = 1;
        } else if (ch < '0' || ch > '9') {
            return 0;
        }
        i += 1;
    }

    return saw_alpha;
}

static void set_error(CompilerSemantic *semantic, const char *message) {
    rt_copy_string(semantic->error_message, sizeof(semantic->error_message), message != 0 ? message : "semantic error");
}

static unsigned int symbol_bucket(const char *name) {
    unsigned int hash = 0;
    while (*name) hash = 33U * hash + (unsigned char)*name++;
    return hash % COMPILER_MAX_SYMBOLS;
}

static int find_symbol_from(const CompilerSemantic *semantic, const char *name, size_t start) {
    unsigned int entry = semantic->buckets[symbol_bucket(name)];
    while (entry > start) {
        const CompilerSymbol *symbol = &semantic->symbols[entry - 1U];
        if (names_equal(symbol->name, name)) return (int)entry - 1;
        entry = symbol->previous;
    }

    return -1;
}

static int find_symbol(const CompilerSemantic *semantic, const char *name) {
    return find_symbol_from(semantic, name, 0U);
}

static int find_symbol_in_current_scope(const CompilerSemantic *semantic, const char *name) {
    return find_symbol_from(semantic, name, semantic->scope_markers[semantic->scope_count - 1U]);
}

void compiler_type_init(CompilerType *type) {
    rt_memset(type, 0, sizeof(*type));
    type->base = COMPILER_BASE_INT;
    type->scalar_bytes = 4U;
}

void compiler_semantic_init(CompilerSemantic *semantic) {
    rt_memset(semantic->buckets, 0, sizeof(semantic->buckets));
    semantic->symbol_count = 0;
    semantic->in_function = 0;
    semantic->error_message[0] = '\0';
    semantic->scope_count = 1U;
    semantic->scope_markers[0] = 0U;
}

int compiler_semantic_enter_scope(CompilerSemantic *semantic) {
    if (semantic->scope_count >= COMPILER_MAX_SCOPES) {
        set_error(semantic, "scope nesting exceeded semantic limits");
        return -1;
    }

    semantic->scope_markers[semantic->scope_count] = semantic->symbol_count;
    semantic->scope_count += 1U;
    return 0;
}

void compiler_semantic_exit_scope(CompilerSemantic *semantic) {
    if (semantic->scope_count <= 1U) {
        return;
    }

    semantic->scope_count -= 1U;
    size_t start = semantic->scope_markers[semantic->scope_count];
    while (semantic->symbol_count > start) {
        --semantic->symbol_count;
        const CompilerSymbol *symbol = &semantic->symbols[semantic->symbol_count];
        semantic->buckets[symbol_bucket(symbol->name)] = symbol->previous;
    }
}

int compiler_semantic_declare(
    CompilerSemantic *semantic,
    const char *name,
    CompilerSymbolKind kind,
    const CompilerType *type,
    int is_definition
) {
    int existing;

    if (name == 0 || name[0] == '\0') {
        return 0;
    }

    existing = find_symbol_in_current_scope(semantic, name);
    if (existing >= 0) {
        CompilerSymbol *symbol = &semantic->symbols[existing];

        if (symbol->kind == COMPILER_SYMBOL_FUNCTION && kind == COMPILER_SYMBOL_FUNCTION) {
            if (!types_are_compatible(&symbol->type, type)) {
                set_error(semantic, "conflicting function declarations");
                return -1;
            }
            if (symbol->defined && is_definition) {
                set_error(semantic, "redefinition of function");
                return -1;
            }
            if (is_definition) {
                symbol->defined = 1;
            }
            const char *signature = symbol->type.signature;
            symbol->type = *type;
            if (!type->signature) symbol->type.signature = signature;
            return 0;
        }

        if (symbol->kind == COMPILER_SYMBOL_OBJECT && kind == COMPILER_SYMBOL_OBJECT) {
            if (!types_are_compatible(&symbol->type, type)) {
                set_error(semantic, "conflicting declaration in the same scope");
                return -1;
            }
            if (semantic->scope_count > 1U && (symbol->defined || is_definition)) {
                set_error(semantic, "duplicate declaration in the same scope");
                return -1;
            }
            if (symbol->defined && is_definition) {
                set_error(semantic, "duplicate declaration in the same scope");
                return -1;
            }
            if (is_definition || symbol->type.base == COMPILER_BASE_UNKNOWN) {
                symbol->type = *type;
            }
            if (is_definition) {
                symbol->defined = 1;
            }
            return 0;
        }

        set_error(semantic, "duplicate declaration in the same scope");
        return -1;
    }

    if (semantic->symbol_count >= COMPILER_MAX_SYMBOLS) {
        set_error(semantic, "symbol table exhausted");
        return -1;
    }

    rt_copy_string(semantic->symbols[semantic->symbol_count].name, sizeof(semantic->symbols[semantic->symbol_count].name), name);
    semantic->symbols[semantic->symbol_count].kind = kind;
    semantic->symbols[semantic->symbol_count].type = *type;
    semantic->symbols[semantic->symbol_count].scope_level = semantic->scope_count - 1U;
    semantic->symbols[semantic->symbol_count].defined = is_definition;
    semantic->symbols[semantic->symbol_count].has_constant_value = 0;
    unsigned int bucket = symbol_bucket(name);
    semantic->symbols[semantic->symbol_count].previous = semantic->buckets[bucket];
    semantic->symbol_count += 1U;
    semantic->buckets[bucket] = (unsigned int)semantic->symbol_count;
    return 0;
}

int compiler_semantic_declare_constant(CompilerSemantic *semantic, const char *name, long long value) {
    CompilerType type;
    CompilerSymbol *symbol;

    compiler_type_init(&type);
    if (compiler_semantic_declare(semantic, name, COMPILER_SYMBOL_ENUM_CONSTANT, &type, 1) != 0) {
        return -1;
    }

    if (name == 0 || name[0] == '\0' || semantic->symbol_count == 0U) {
        set_error(semantic, "failed to register constant");
        return -1;
    }

    symbol = &semantic->symbols[semantic->symbol_count - 1U];
    if (!names_equal(symbol->name, name) || symbol->kind != COMPILER_SYMBOL_ENUM_CONSTANT) {
        set_error(semantic, "failed to register constant");
        return -1;
    }

    symbol->constant_value = value;
    symbol->has_constant_value = 1;
    return 0;
}

int compiler_semantic_use_identifier(CompilerSemantic *semantic, const char *name, int as_function_call) {
    int index;

    if (name == 0 || name[0] == '\0' || is_macro_like_name(name)) {
        return 0;
    }

    index = find_symbol(semantic, name);
    if (index < 0) {
        if (as_function_call && (!rt_strncmp(name, "__builtin_", 10) || !rt_strncmp(name, "__atomic_", 9) ||
                                 names_equal(name, "__sync_synchronize") || names_equal(name, "memset") ||
                                 names_equal(name, "memcpy") || names_equal(name, "memmove") ||
                                 names_equal(name, "memcmp") || names_equal(name, "strlen") ||
                                 names_equal(name, "strcmp"))) return 0;
        set_error(semantic, as_function_call ? "call to undeclared function" : "use of undeclared identifier");
        return -1;
    }

    if (semantic->symbols[index].kind == COMPILER_SYMBOL_TYPEDEF) {
        set_error(semantic, "type name used where an expression was expected");
        return -1;
    }

    if (as_function_call &&
        semantic->symbols[index].kind != COMPILER_SYMBOL_FUNCTION &&
        !semantic->symbols[index].type.pointer_depth && !semantic->symbols[index].type.is_function) {
        set_error(semantic, "called object is not a function");
        return -1;
    }

    return 0;
}

int compiler_semantic_lookup_constant(const CompilerSemantic *semantic, const char *name, long long *value_out) {
    int index;

    if (name == 0 || name[0] == '\0' || value_out == 0) {
        return -1;
    }

    index = find_symbol(semantic, name);
    if (index < 0 || !semantic->symbols[index].has_constant_value) {
        return -1;
    }

    *value_out = semantic->symbols[index].constant_value;
    return 0;
}

int compiler_semantic_lookup_symbol_type(const CompilerSemantic *semantic, const char *name, CompilerType *type_out) {
    int index;

    if (semantic == 0 || name == 0 || name[0] == '\0' || type_out == 0) {
        return -1;
    }

    index = find_symbol(semantic, name);
    if (index < 0 || semantic->symbols[index].kind == COMPILER_SYMBOL_ENUM_CONSTANT) {
        return -1;
    }

    *type_out = semantic->symbols[index].type;
    return 0;
}

int compiler_semantic_update_symbol_type(CompilerSemantic *semantic, const char *name, const CompilerType *type) {
    int index;

    if (semantic == 0 || name == 0 || name[0] == '\0' || type == 0) {
        return -1;
    }

    index = find_symbol(semantic, name);
    if (index < 0 || semantic->symbols[index].kind != COMPILER_SYMBOL_OBJECT) {
        return -1;
    }

    semantic->symbols[index].type = *type;
    return 0;
}

int compiler_semantic_lookup_typedef(const CompilerSemantic *semantic, const char *name, CompilerType *type_out) {
    int index;

    if (semantic == 0 || name == 0 || name[0] == '\0' || type_out == 0) {
        return -1;
    }

    index = find_symbol(semantic, name);
    if (index < 0 || semantic->symbols[index].kind != COMPILER_SYMBOL_TYPEDEF) {
        return -1;
    }

    *type_out = semantic->symbols[index].type;
    return 0;
}

void compiler_semantic_begin_function(CompilerSemantic *semantic, const CompilerType *type) {
    semantic->current_function_type = *type;
    semantic->in_function = 1;
}

void compiler_semantic_end_function(CompilerSemantic *semantic) {
    semantic->in_function = 0;
    compiler_type_init(&semantic->current_function_type);
}

int compiler_semantic_check_return(CompilerSemantic *semantic, int has_value) {
    if (!semantic->in_function) {
        return 0;
    }

    if (!has_value && (semantic->current_function_type.base != COMPILER_BASE_VOID ||
                       semantic->current_function_type.pointer_depth)) {
        set_error(semantic, "non-void function must return a value");
        return -1;
    }
    if (semantic->current_function_type.base == COMPILER_BASE_VOID &&
        semantic->current_function_type.pointer_depth == 0 &&
        has_value) {
        set_error(semantic, "void function should not return a value");
        return -1;
    }

    return 0;
}

const char *compiler_semantic_error_message(const CompilerSemantic *semantic) {
    return semantic->error_message;
}
