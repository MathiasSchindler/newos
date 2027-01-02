/* IR prescan and assembly dispatch helpers. */

#include "backend_arm64.h"

#include <limits.h>

static int parse_const_line(const char *line, char *name, size_t name_size, long long *value_out) {
    const char *cursor = skip_spaces(line + 6);
    size_t out = 0;

    while (*cursor != '\0' && *cursor != ' ' && *cursor != '=' && out + 1 < name_size) {
        name[out++] = *cursor++;
    }
    name[out] = '\0';
    cursor = skip_spaces(cursor);
    if (*cursor == '=') {
        cursor = skip_spaces(cursor + 1);
    }

    return parse_signed_value(cursor, value_out);
}

static int parse_aggregate_line(const char *line,
                                char *kind,
                                size_t kind_size,
                                char *name,
                                size_t name_size,
                                int *size_out,
                                int *align_out) {
    const char *cursor = skip_spaces(line + 9);
    char number_text[32];
    long long size_value = 0;
    long long align_value = 0;

    cursor = copy_next_word(cursor, kind, kind_size);
    cursor = copy_next_word(cursor, name, name_size);
    cursor = copy_next_word(cursor, number_text, sizeof(number_text));
    if (number_text[0] == '\0' || parse_signed_value(number_text, &size_value) != 0) {
        return -1;
    }
    cursor = copy_next_word(cursor, number_text, sizeof(number_text));
    if (number_text[0] == '\0' || parse_signed_value(number_text, &align_value) != 0) {
        return -1;
    }

    if (size_out != 0) {
        *size_out = (int)size_value;
    }
    if (align_out != 0) {
        *align_out = (int)align_value;
    }
    return 0;
}

static int parse_member_line(const char *line,
                             char *aggregate_name,
                             size_t aggregate_name_size,
                             char *member_name,
                             size_t member_name_size,
                             int *offset_out,
                             char *type_text,
                             size_t type_text_size) {
    const char *cursor = skip_spaces(line + 6);
    char number_text[32];
    long long offset = 0;
    const char *type_start;
    size_t type_length = 0;

    cursor = copy_next_word(cursor, aggregate_name, aggregate_name_size);
    cursor = copy_next_word(cursor, member_name, member_name_size);
    cursor = copy_next_word(cursor, number_text, sizeof(number_text));
    if (number_text[0] == '\0' || parse_signed_value(number_text, &offset) != 0) {
        return -1;
    }
    type_start = cursor;
    while (type_start[type_length] != '\0' && type_length + 1 < type_text_size) {
        type_text[type_length] = type_start[type_length];
        type_length += 1U;
    }
    while (type_length > 0U && type_text[type_length - 1U] == ' ') {
        type_length -= 1U;
    }
    type_text[type_length] = '\0';

    if (offset_out != 0) {
        *offset_out = (int)offset;
    }
    return aggregate_name[0] != '\0' && member_name[0] != '\0' ? 0 : -1;
}

static int aligned_function_stack_bytes(int stack_bytes) {
    if (stack_bytes <= 0) {
        return 0;
    }
    return (stack_bytes + 15) & ~15;
}

static BackendFunctionName *lookup_function_info(BackendState *state, const char *name) {
    int index = find_function_index(state, name);
    return index < 0 ? 0 : &state->functions[index];
}

static int is_identifier_char(char ch) {
    return (ch >= 'a' && ch <= 'z') ||
           (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') ||
           ch == '_';
}

int line_references_identifier(const char *line, const char *name) {
    size_t name_length;
    size_t i = 0;
    int in_string = 0;
    int in_char = 0;

    if (line == 0 || name == 0 || name[0] == '\0') {
        return 0;
    }
    name_length = rt_strlen(name);

    while (line[i] != '\0') {
        if ((in_string || in_char) && line[i] == '\\' && line[i + 1U] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && line[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && line[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (!in_string && !in_char &&
            (i == 0U || !is_identifier_char(line[i - 1U])) &&
            rt_strncmp(line + i, name, name_length) == 0 &&
            !is_identifier_char(line[i + name_length])) {
            return 1;
        }
        i += 1U;
    }
    return 0;
}

static int is_void_discard_identifier_expr(const char *expr) {
    const char *cursor = skip_spaces(expr);

    if (!starts_with(cursor, "(void)")) {
        return 0;
    }
    cursor = skip_spaces(cursor + 6);
    if (!((*cursor >= 'a' && *cursor <= 'z') || (*cursor >= 'A' && *cursor <= 'Z') || *cursor == '_')) {
        return 0;
    }
    cursor += 1;
    while (is_identifier_char(*cursor)) {
        cursor += 1;
    }
    return *skip_spaces(cursor) == '\0';
}

static int compound_literal_type_stack_bytes(const BackendState *state, const char *text, size_t start, size_t end) {
    char type_text[128];
    char first_identifier[COMPILER_IR_NAME_CAPACITY];
    size_t out = 0;
    size_t i = start;
    int aggregate_size;

    while (i < end && (text[i] == ' ' || text[i] == '\t')) {
        i += 1U;
    }
    while (end > i && (text[end - 1U] == ' ' || text[end - 1U] == '\t')) {
        end -= 1U;
    }
    while (i < end && out + 1U < sizeof(type_text)) {
        type_text[out++] = text[i++];
    }
    type_text[out] = '\0';

    aggregate_size = lookup_aggregate_size(state, type_text);
    if (aggregate_size > 0) {
        return aggregate_size;
    }

    first_identifier[0] = '\0';
    i = 0;
    while (type_text[i] != '\0') {
        if ((type_text[i] >= 'A' && type_text[i] <= 'Z') ||
            (type_text[i] >= 'a' && type_text[i] <= 'z') ||
            type_text[i] == '_') {
            size_t first_length = 0;

            while ((type_text[i + first_length] >= 'A' && type_text[i + first_length] <= 'Z') ||
                   (type_text[i + first_length] >= 'a' && type_text[i + first_length] <= 'z') ||
                   (type_text[i + first_length] >= '0' && type_text[i + first_length] <= '9') ||
                   type_text[i + first_length] == '_') {
                if (first_length + 1U < sizeof(first_identifier)) {
                    first_identifier[first_length] = type_text[i + first_length];
                }
                first_length += 1U;
            }
            if (first_length < sizeof(first_identifier)) {
                first_identifier[first_length] = '\0';
            } else {
                first_identifier[sizeof(first_identifier) - 1U] = '\0';
            }
            break;
        }
        i += 1U;
    }

    if (first_identifier[0] != '\0') {
        char aggregate_name[128];
        if (names_equal(first_identifier, "struct") || names_equal(first_identifier, "union")) {
            const char *cursor = type_text + rt_strlen(first_identifier);
            size_t name_out = rt_strlen(first_identifier) + 1U;
            rt_copy_string(aggregate_name, sizeof(aggregate_name), first_identifier);
            aggregate_name[rt_strlen(aggregate_name)] = ':';
            aggregate_name[name_out] = '\0';
            while (*cursor == ' ' || *cursor == '\t') {
                cursor += 1;
            }
            rt_copy_string(aggregate_name + name_out, sizeof(aggregate_name) - name_out, cursor);
        } else {
            rt_copy_string(aggregate_name, sizeof(aggregate_name), "struct:");
            rt_copy_string(aggregate_name + 7, sizeof(aggregate_name) - 7, first_identifier);
        }
        aggregate_size = lookup_aggregate_size(state, aggregate_name);
        if (aggregate_size > 0) {
            return aggregate_size;
        }
    }

    return decl_slot_size(state, type_text);
}

static int compound_literal_stack_bytes(const BackendState *state, const char *text) {
    int bytes = 0;
    int in_string = 0;
    int in_char = 0;
    size_t i = 0;

    while (text[i] != '\0') {
        if ((in_string || in_char) && text[i] == '\\' && text[i + 1] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && text[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && text[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (!in_string && !in_char && text[i] == ')') {
            size_t j = i + 1U;
            while (text[j] == ' ' || text[j] == '\t') {
                j += 1U;
            }
            if (text[j] == '{') {
                size_t start = i;
                int depth = 0;

                while (start > 0) {
                    if (text[start] == ')') {
                        depth += 1;
                    } else if (text[start] == '(') {
                        depth -= 1;
                        if (depth == 0) {
                            break;
                        }
                    }
                    start -= 1U;
                }
                if (text[start] == '(') {
                    bytes += compound_literal_type_stack_bytes(state, text, start + 1U, i);
                } else {
                    bytes += backend_stack_slot_size(state);
                }
            }
        }
        i += 1U;
    }

    return bytes;
}

static int prescan_ir(BackendState *state, const CompilerIr *ir) {
    size_t i;
    int in_function = 0;
    char current_function[COMPILER_IR_NAME_CAPACITY];
    int current_param_index = 0;
    BackendFunctionName *function_info = 0;
    int current_local_index = 0;

    current_function[0] = '\0';

    for (i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];

        const IrInstruction *op = &ir->instructions[i];
        if (op->op == IR_DECL && op->function && op->storage >= IR_GLOBAL) {
            if (add_function_name(state, op->name, op->storage == IR_GLOBAL, op->type)) return -1;
        } else if (starts_with(line, "func ")) {
            if (add_function_name(state, op->name, 0, "") != 0) {
                return -1;
            }
        }

        if (starts_with(line, "signature ")) {
            char signature[66];
            const char *name = copy_next_word(line + 10, signature, sizeof(signature));
            if (add_function_name(state, name, 0, "")) return -1;
            BackendFunctionName *fn = lookup_function_info(state, name);
            if (!fn) return -1;
            rt_copy_string(fn->signature, sizeof(fn->signature), signature);
            for (size_t j = 0; j < 64 && signature[j]; ++j)
                if (signature[j] == 'q' || signature[j] == 'Q') fn->wide_param_mask |= 1ULL << j;
        }

        if (starts_with(line, "aggregate ")) {
            char kind[16];
            char name[COMPILER_IR_NAME_CAPACITY];
            int size_bytes = 0;
            int align_bytes = 0;

            if (parse_aggregate_line(line, kind, sizeof(kind), name, sizeof(name), &size_bytes, &align_bytes) == 0 &&
                add_aggregate_layout(state, name, names_equal(kind, "union"), size_bytes, align_bytes) < 0) {
                return -1;
            }
        }

        if (starts_with(line, "member ")) {
            char aggregate_name[COMPILER_IR_NAME_CAPACITY];
            char member_name[COMPILER_IR_NAME_CAPACITY];
            char type_text[128];
            int offset = 0;

            if (parse_member_line(line,
                                  aggregate_name,
                                  sizeof(aggregate_name),
                                  member_name,
                                  sizeof(member_name),
                                  &offset,
                                  type_text,
                                  sizeof(type_text)) == 0 &&
                add_aggregate_member(state, aggregate_name, member_name, type_text, offset) < 0) {
                return -1;
            }
        }

        if (starts_with(line, "const ")) {
            char name[COMPILER_IR_NAME_CAPACITY];
            long long value = 0;

            if (parse_const_line(line, name, sizeof(name), &value) == 0 &&
                add_constant(state, name, value) != 0) {
                return -1;
            }
        }
    }

    for (i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];
        const IrInstruction *op = &ir->instructions[i];

        if (starts_with(line, "func ")) {
            in_function = 1;
            current_param_index = 0;
            current_local_index = 0;
            rt_copy_string(current_function, sizeof(current_function), op->name);
            function_info = lookup_function_info(state, current_function);
            if (!function_info) return -1;
            if (backend_is_aarch64(state)) {
                BackendFunctionName *fn = function_info;
                /* x12-x15 are also aggregate-copy scratch. Only scalar leaves
                   without any possible direct or indirect call may retain them. */
                fn->arm_scalar_leaf = !fn->returns_object;
                fn->return_count = 0;
                size_t j = i + 1;
                for (; j < ir->count && !starts_with(ir->lines[j], "endfunc "); ++j) {
                    const char *body = ir->lines[j];
                    if (ir->instructions[j].op == IR_RETURN) ++fn->return_count;
                    if (starts_with(body, "eval ") && is_void_discard_identifier_expr(body + 5)) continue;
                    if (ir->instructions[j].calls || ir->instructions[j].indirect_call || text_contains(body, "struct:") ||
                        text_contains(body, "union:") || text_contains(body, ".") || text_contains(body, "{"))
                        fn->arm_scalar_leaf = 0;
                }
                if (arm_allocate_function(state, fn, i + 1, j)) return -1;
                if (!fn->global && !(ir->disabled_optimizations & COMPILER_DISABLE_INLINE) &&
                    (arm_neon_type(fn->return_type) || fn->signature[0] == 'V')) {
                    fn->arm_leaf = &ir->instructions[i+1];
                    fn->arm_leaf_length = j - i - 1;
                }
            }
            continue;
        }
        if (starts_with(line, "endfunc ")) {
            in_function = 0;
            function_info = 0;
            current_function[0] = '\0';
            current_param_index = 0;
            current_local_index = 0;
            continue;
        }

        if (in_function && op->op == IR_DECL) {
            const char *type_text = op->type;
            const char *name = op->name;
            int slot_size;

            if (op->storage == IR_PARAM || op->storage == IR_LOCAL) {
                const IrUsage *use = op->usage;
                if (!use) {
                    backend_set_error_with_line(state->backend, "unbound declaration in IR", line);
                    return -1;
                }
                int used_param = 1;

                if (op->storage == IR_PARAM) {
                    if (function_info && current_param_index < 64 && text_contains(type_text, "__int128") &&
                        !text_contains(type_text, "*") && !text_contains(type_text, "["))
                        function_info->wide_param_mask |= 1ULL << current_param_index;
                    used_param = use->used;
                    if (!used_param && function_info != 0 && current_param_index < 64) {
                        function_info->unused_param_mask |= 1ULL << (unsigned int)current_param_index;
                    }
                    int cache = 0;
                    if (!compiler_ir_volatile_object(ir, name) && used_param && function_info &&
                        current_param_index < 64 && (backend_is_aarch64(state) || function_info->cached_param_count < 5)) {
                        if (backend_is_aarch64(state))
                            cache = (function_info->cached_param_mask & (1ULL << current_param_index)) != 0;
                        else
                            cache = current_param_index + function_info->returns_object < backend_register_arg_limit(state) &&
                                    !use->modified && !use->address_taken && !use->shadowed &&
                                    !text_contains(type_text, "__int128") && !text_contains(type_text, "double") &&
                                    (text_contains(type_text, "[") ? use->uses >= 2 :
                                     !decl_requires_object_storage(type_text) && use->uses >= 3);
                    }
                    if (cache) {
                        function_info->cached_param_mask |= 1ULL << (unsigned int)current_param_index;
                        function_info->cached_param_count += 1;
                        current_param_index += 1;
                        continue;
                    }
                    current_param_index += 1;
                }
                if (op->storage == IR_PARAM && !used_param) {
                    continue;
                }
                int cache_local = 0;
                if (!compiler_ir_volatile_object(ir, name) && op->storage == IR_LOCAL && function_info != 0 && current_local_index < 64 &&
                    (backend_is_aarch64(state) || function_info->cached_param_count + function_info->cached_local_count < 5)) {
                    cache_local = backend_is_aarch64(state) ? (function_info->cached_local_mask & (1ULL << current_local_index)) != 0
                        : !use->shadowed && !use->address_taken && !use->complex_update &&
                          !use->before_store && use->stores && use->uses >= use->stores + 3 &&
                          !text_contains(type_text, "__int128") && !decl_requires_object_storage(type_text);
                }
                if (cache_local) {
                    function_info->cached_local_mask |= 1ULL << (unsigned int)current_local_index;
                    function_info->cached_local_count += 1;
                    current_local_index += 1;
                    continue;
                }
                if (op->storage == IR_LOCAL) {
                    current_local_index += 1;
                }
                if (op->storage == IR_PARAM && text_contains(type_text, "[")) {
                    slot_size = backend_stack_slot_size(state);
                } else {
                    slot_size = decl_slot_size(state, type_text);
                }
                if (function_info != 0) {
                    function_info->stack_bytes += slot_size;
                }
                continue;
            }
        }

        if (in_function && current_function[0] != '\0') {
            int compound_bytes = compound_literal_stack_bytes(state, line);
            if (ir->instructions[i].indirect_call) function_info->has_call = 1;
            for (const IrOperand *call = ir->instructions[i].calls; call; call = call->next_call) {
                function_info->has_call = 1;
                if (call->declaration) continue;
                const BackendFunctionName *callee = lookup_function_info(state, call->token.text);
                if (!callee || !callee->returns_object) continue;
                int callret_bytes = decl_slot_size(state, callee->return_type);
                if (callret_bytes > function_info->callret_bytes) {
                    function_info->callret_bytes = callret_bytes;
                    function_info->needs_callret = 1;
                }
            }
            if (compound_bytes > 0) {
                if (function_info != 0) {
                    function_info->stack_bytes += compound_bytes;
                }
            }
        }

        if (starts_with(line, "const ")) {
            char name[COMPILER_IR_NAME_CAPACITY];
            long long value = 0;

            if (parse_const_line(line, name, sizeof(name), &value) == 0 &&
                add_constant(state, name, value) != 0) {
                return -1;
            }
            continue;
        }

        if (op->op == IR_DECL && !op->function) {
            const char *type_text = op->type;
            const char *name = op->name;
            int has_global_linkage = op->storage == IR_GLOBAL;
            int global_index = -1;
            int is_local_static = op->storage == IR_STATIC_LOCAL;

            if (op->storage >= IR_STATIC_LOCAL && !is_function_name(state, name)) {
                char static_symbol[COMPILER_IR_NAME_CAPACITY];
                const char *global_name = name;
                int has_storage = op->storage != IR_EXTERN;

                if (is_local_static) {
                    build_static_local_symbol_name(state, current_function, name, static_symbol, sizeof(static_symbol));
                    global_name = static_symbol;
                }
                global_index = add_global(state,
                                          global_name,
                                          type_text,
                                          decl_requires_object_storage(type_text),
                                          decl_pointer_depth(type_text),
                                          decl_char_based(type_text),
                                          should_prefer_word_index(name, type_text),
                                          has_global_linkage,
                                          has_storage);
                if (global_index < 0) {
                    return -1;
                }
            }
            if (global_index >= 0 && i + 1U < ir->count && starts_with(ir->lines[i + 1U], "initg ")) {
                const char *next = op[1].expression;
                if (next && names_equal(op[1].name, name)) {
                    state->globals[global_index].init_text = next;
                    maybe_apply_array_initializer_length(state, state->globals[global_index].type_text,
                                                         sizeof(state->globals[global_index].type_text), next);
                }
            }
            continue;
        }
    }

    return 0;
}

static int cached_register_save_offset(int index) {
    return (index + 1) * 8;
}

static int arm_save_only_frame(const BackendState *state) {
    return state->reserved_stack_size == ((state->saved_register_count * 8 + 15) & ~15);
}

static int emit_cached_register_save_restore(BackendState *state, int restore) {
    int index;

    if (backend_is_aarch64(state)) {
        int count = (state->saved_register_count + 1) & ~1;
        int folded = count && arm_save_only_frame(state);
        if (folded && !restore && arm_pair(state, 1, 17 + count, 18 + count, ARM_SP,
                                          -state->reserved_stack_size, A64_PRE_INDEX)) return -1;
        for (index = 0; index < count - (folded ? 2 : 0); index += 2) {
            if (arm_pair(state, !restore, 19 + index, 20 + index, 29, -(index + 2) * 8, A64_OFFSET)) return -1;
        }
        if (folded && restore) return arm_pair(state, 0, 17 + count, 18 + count, ARM_SP,
                                               state->reserved_stack_size, A64_POST_INDEX);
        return 0;
    }
    for (index = 0; index < state->saved_register_count; ++index) {
        char line[96];
        char offset_text[32];
        const char *reg = backend_x86_cached_register_name(index);

        if (reg == 0) {
            backend_set_error(state->backend, "invalid cached register save slot");
            return -1;
        }
        rt_unsigned_to_string((unsigned long long)cached_register_save_offset(index), offset_text, sizeof(offset_text));
        if (restore) {
            rt_copy_string(line, sizeof(line), "movq -");
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), offset_text);
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), "(%rbp), ");
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
        } else {
            rt_copy_string(line, sizeof(line), "movq ");
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), reg);
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", -");
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), offset_text);
            rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), "(%rbp)");
        }
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
    }
    return 0;
}

static int begin_function(BackendState *state, const char *name) {
    char symbol[COMPILER_IR_NAME_CAPACITY];
    BackendFunctionName *function_info = lookup_function_info(state, name);
    if (!function_info) {
        backend_set_error_with_line(state->backend, "missing function metadata", name);
        return -1;
    }
    int export_symbol = function_info->global;
    int returns_object = function_info->returns_object;
    const char *return_type = function_info->return_type;
    state->in_function = 1;
    state->local_count = 0;
    reset_local_index(state);
    state->local_scope_count = 0;
    state->param_count = returns_object ? 1 : 0;
    state->gpr_param_count = returns_object && !backend_is_aarch64(state) ? 1 : 0;
    state->xmm_param_count = 0;
    state->stack_arg_bytes = 0;
    state->shared_epilogue = 0;
    state->frameless_function = 0;
    state->stack_size = 0;
    state->arm_scalar_leaf = backend_is_aarch64(state) && function_info && function_info->arm_scalar_leaf;
    state->saved_register_count = (!state->arm_scalar_leaf && function_info != 0)
                                      ? (backend_is_aarch64(state) ? function_info->arm_reg_count :
                                         function_info->cached_param_count + function_info->cached_local_count)
                                      : 0;
    state->cached_param_count = 0;
    state->cached_local_count = 0;
    state->local_decl_count = 0;
    state->reserved_stack_size = aligned_function_stack_bytes(function_info->stack_bytes);
    int save_bytes = state->saved_register_count * 8;
    if (backend_is_aarch64(state)) save_bytes = (save_bytes + 15) & ~15;
    state->reserved_stack_size += save_bytes;
    if (function_info != 0 && function_info->needs_callret) {
        state->reserved_stack_size += function_info->callret_bytes > 0 ? function_info->callret_bytes : BACKEND_ARRAY_STACK_BYTES;
    }
    if (returns_object) {
        state->reserved_stack_size += backend_stack_slot_size(state);
        state->reserved_stack_size += decl_slot_size(state, return_type);
    }
    state->reserved_stack_size = aligned_function_stack_bytes(state->reserved_stack_size);
    state->frameless_function = (!backend_is_aarch64(state) || state->arm_scalar_leaf) && state->reserved_stack_size == 0 &&
                                !returns_object && (function_info == 0 || !function_info->has_call);
    rt_copy_string(state->current_function, sizeof(state->current_function), name);
    format_symbol_name(state, name, symbol, sizeof(symbol));

    if (state->backend->function_sections && backend_supports_named_sections(state)) {
        char section_name[256];

        rt_copy_string(section_name, sizeof(section_name), ".text.");
        rt_copy_string(section_name + rt_strlen(section_name), sizeof(section_name) - rt_strlen(section_name), symbol);
        if (emit_named_section(state, section_name, "ax", "progbits", "failed to emit text section") != 0) {
            return -1;
        }
    } else if (emit_line(state, ".text") != 0) {
        backend_set_error(state->backend, "failed to emit text section");
        return -1;
    }
    if (backend_is_aarch64(state) && emit_line(state, ".p2align 2") != 0) {
        backend_set_error(state->backend, "failed to emit function alignment");
        return -1;
    }
    if (export_symbol) {
        if (emit_text(state, ".globl ") != 0 || emit_line(state, symbol) != 0) {
            backend_set_error(state->backend, "failed to emit function label");
            return -1;
        }
    }
    if (emit_text(state, symbol) != 0 || emit_line(state, ":") != 0) {
        backend_set_error(state->backend, "failed to emit function label");
        return -1;
    }
    if (state->frameless_function) {
        return 0;
    }

    if (backend_is_aarch64(state)) {
        if (arm_pair(state, 1, 29, 30, ARM_SP, -16, A64_PRE_INDEX) ||
            arm_regs(state, A64_MOV, 1, 29, ARM_SP, 0, 0)) {
            backend_set_error(state->backend, "failed to emit AArch64 function prologue");
            return -1;
        }
        if (!arm_save_only_frame(state)) {
            if (state->reserved_stack_size <= 4095) {
                if (arm_immediate(state, A64_SUB, 1, ARM_SP, ARM_SP, state->reserved_stack_size)) return -1;
            } else {
                if (arm_constant(state, 9, state->reserved_stack_size) ||
                    arm_regs(state, A64_SUB, 1, ARM_SP, ARM_SP, 9, 0)) {
                    return -1;
                }
            }
        }
    } else if (emit_instruction(state, "pushq %rbp") != 0 ||
               emit_instruction(state, "movq %rsp, %rbp") != 0) {
        backend_set_error(state->backend, "failed to emit x86_64 function prologue");
        return -1;
    } else if (state->reserved_stack_size > 0) {
        char line[64];
        char size_text[32];
        rt_unsigned_to_string((unsigned long long)state->reserved_stack_size, size_text, sizeof(size_text));
        rt_copy_string(line, sizeof(line), "subq $");
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), size_text);
        rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ", %rsp");
        if (emit_instruction(state, line) != 0) {
            return -1;
        }
    }

    if (emit_cached_register_save_restore(state, 0) != 0) {
        return -1;
    }
    state->stack_size = save_bytes;

    if (function_info != 0 && function_info->needs_callret) {
        int callret_bytes = function_info->callret_bytes > 0 ? function_info->callret_bytes : BACKEND_ARRAY_STACK_BYTES;
        char callret_type[64];
        char size_text[32];

        rt_unsigned_to_string((unsigned long long)callret_bytes, size_text, sizeof(size_text));
        rt_copy_string(callret_type, sizeof(callret_type), "char[");
        rt_copy_string(callret_type + rt_strlen(callret_type), sizeof(callret_type) - rt_strlen(callret_type), size_text);
        rt_copy_string(callret_type + rt_strlen(callret_type), sizeof(callret_type) - rt_strlen(callret_type), "]");
        if (allocate_local(state, "__callret", callret_type, callret_bytes, 1, 0, 1, 0) != 0) {
            return -1;
        }
    }

    if (returns_object) {
        int retbuf_index;
        char offset_text[32];
        char asm_line[128];

        if (allocate_local(state,
                           "__retobj",
                           return_type,
                           decl_slot_size(state, return_type),
                           decl_requires_object_storage(return_type),
                           decl_pointer_depth(return_type),
                           decl_char_based(return_type),
                           should_prefer_word_index("__retobj", return_type)) != 0 ||
            allocate_local(state, "__retbuf", "void*", backend_stack_slot_size(state), 0, 1, 0, 1) != 0) {
            return -1;
        }
        retbuf_index = find_local(state, "__retbuf");
        rt_unsigned_to_string((unsigned long long)state->locals[retbuf_index].offset, offset_text, sizeof(offset_text));
        if (backend_is_aarch64(state)) {
            if (arm_small_object(state, return_type) &&
                emit_local_address(state, state->locals[find_local(state, "__retobj")].offset, "x8")) return -1;
            return arm_frame_store(state, 8, state->locals[retbuf_index].offset);
        } else {
            rt_copy_string(asm_line, sizeof(asm_line), "movq %rdi, -");
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), offset_text);
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp)");
        }
        if (emit_instruction(state, asm_line) != 0) {
            return -1;
        }
    }
    return 0;
}

static int end_function(BackendState *state) {
    state->in_function = 0;
    state->local_count = 0;
    state->local_scope_count = 0;
    state->param_count = 0;
    state->gpr_param_count = 0;
    state->xmm_param_count = 0;
    state->shared_epilogue = 0;
    state->frameless_function = 0;
    state->stack_size = 0;
    state->reserved_stack_size = 0;
    state->saved_register_count = 0;
    state->cached_param_count = 0;
    state->cached_local_count = 0;
    state->local_decl_count = 0;
    backend_invalidate_block_cache(state);
    state->current_ir_index = -1;
    state->current_function[0] = '\0';
    return 0;
}

static int enter_local_scope(BackendState *state) {
    if (state->local_scope_count >= COMPILER_BACKEND_MAX_LOCAL_SCOPES) {
        backend_set_error(state->backend, "local scope nesting exceeded backend limits");
        return -1;
    }
    state->local_scope_markers[state->local_scope_count] = state->local_count;
    state->alias_scope_markers[state->local_scope_count] = state->alias_count;
    state->local_scope_count += 1U;
    return 0;
}

static void exit_local_scope(BackendState *state) {
    if (state->local_scope_count == 0U) {
        return;
    }
    state->local_scope_count -= 1U;
    state->local_count = state->local_scope_markers[state->local_scope_count];
    state->alias_count = state->alias_scope_markers[state->local_scope_count];
    rebuild_local_index(state);
    backend_invalidate_block_cache(state);
}

static int emit_label(BackendState *state, const char *name);

static int emit_function_return(BackendState *state) {
    if (backend_is_aarch64(state)) {
        if (!state->frameless_function) {
            if (state->shared_epilogue) return arm_branch(state, A64_ALWAYS, ".epilogue");
            const BackendFunctionName *fn = lookup_function_info(state, state->current_function);
            if (fn && fn->return_count > 1) {
                if (emit_label(state, ".epilogue")) return -1;
                state->shared_epilogue = 1;
            }
        }
        if (!state->frameless_function && (emit_cached_register_save_restore(state, 1) ||
            (!arm_save_only_frame(state) && arm_regs(state, A64_MOV, 1, ARM_SP, 29, 0, 0)) ||
            arm_pair(state, 0, 29, 30, ARM_SP, 16, A64_POST_INDEX))) return -1;
        return arm_fixed(state, 0xd65f03c0U, "ret");
    }
    if (state->frameless_function) {
        return emit_instruction(state, "ret");
    }
    if (emit_cached_register_save_restore(state, 1) != 0) {
        return -1;
    }
    return emit_instruction(state, "leave") == 0 && emit_instruction(state, "ret") == 0 ? 0 : -1;
}

static int emit_normalize_integer_return(BackendState *state) {
    const char *type = function_return_type(state, state->current_function);
    int is_unsigned;

    if (type == 0 || type[0] == '\0' || text_contains(type, "*") || text_contains(type, "long")) {
        return 0;
    }
    is_unsigned = type_is_unsigned_like(type);
    if (text_contains(type, "char")) {
        if (backend_is_aarch64(state)) {
            return is_unsigned ? arm_immediate(state, A64_AND, 1, 0, 0, 255) :
                                 arm_regs(state, A64_SXTB, 1, 0, 0, 0, 0);
        }
        return emit_instruction(state, is_unsigned ? "movzbl %al, %eax" : "movsbq %al, %rax");
    }
    if (text_contains(type, "short")) {
        if (backend_is_aarch64(state)) {
            return is_unsigned ? arm_immediate(state, A64_AND, 1, 0, 0, 65535) :
                                 arm_regs(state, A64_SXTH, 1, 0, 0, 0, 0);
        }
        return emit_instruction(state, is_unsigned ? "movzwl %ax, %eax" : "movswq %ax, %rax");
    }
    if (text_contains(type, "int") || names_equal(skip_spaces(type), "signed") || names_equal(skip_spaces(type), "unsigned")) {
        if (backend_is_aarch64(state)) {
            return arm_regs(state, is_unsigned ? A64_UXTW : A64_SXTW, 1, 0, 0, 0, 0);
        }
        return emit_instruction(state, is_unsigned ? "movl %eax, %eax" : "movslq %eax, %rax");
    }
    return 0;
}

static int emit_x86_64_syscall_inline_asm(BackendState *state) {
    if (backend_is_aarch64(state)) {
        backend_set_error(state->backend, "syscall inline asm is only supported on x86_64");
        return -1;
    }
    if ((find_local(state, "rdi") >= 0 && emit_load_name_into_register(state, "rdi", "%rdi") != 0) ||
        (find_local(state, "rsi") >= 0 && emit_load_name_into_register(state, "rsi", "%rsi") != 0) ||
        (find_local(state, "rdx") >= 0 && emit_load_name_into_register(state, "rdx", "%rdx") != 0) ||
        (find_local(state, "r10") >= 0 && emit_load_name_into_register(state, "r10", "%r10") != 0) ||
        (find_local(state, "r8") >= 0 && emit_load_name_into_register(state, "r8", "%r8") != 0) ||
        (find_local(state, "r9") >= 0 && emit_load_name_into_register(state, "r9", "%r9") != 0) ||
        emit_load_name_into_register(state, "rax", "%rax") != 0 ||
        emit_instruction(state, "syscall") != 0 ||
        emit_store_name(state, "rax") != 0) {
        return -1;
    }
    return 0;
}

static void make_switch_label(char *buffer,
                              size_t buffer_size,
                              unsigned int switch_id,
                              const char *kind,
                              unsigned int case_index) {
    char digits[32];

    rt_copy_string(buffer, buffer_size, "switch");
    rt_unsigned_to_string((unsigned long long)switch_id, digits, sizeof(digits));
    rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
    rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "_");
    rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), kind);
    if (names_equal(kind, "case")) {
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), "_");
        rt_unsigned_to_string((unsigned long long)case_index, digits, sizeof(digits));
        rt_copy_string(buffer + rt_strlen(buffer), buffer_size - rt_strlen(buffer), digits);
    }
}

static int emit_switch_dispatch(BackendState *state,
                                const CompilerIr *ir,
                                size_t line_index,
                                const char *expr) {
    BackendSwitchContext *context;
    size_t scan = line_index + 1U;
    int depth = 1;
    unsigned int switch_id = state->label_counter++;

    if (state->switch_depth >= COMPILER_BACKEND_MAX_SWITCH_DEPTH) {
        backend_set_error(state->backend, "switch nesting exceeded backend capacity");
        return -1;
    }

    context = &state->switch_stack[state->switch_depth];
    rt_memset(context, 0, sizeof(*context));
    context->switch_id = switch_id;
    make_switch_label(context->end_label, sizeof(context->end_label), switch_id, "end", 0);
    make_switch_label(context->default_label, sizeof(context->default_label), switch_id, "default", 0);

    ExprParser probe;
    char selector[128];
    expr_begin(&probe, state, expr);
    expr_value_type(&probe, selector, 1);
    int narrow = type_storage_bytes_text(state, selector) <= 4;
    if (emit_expression(state, expr) != 0) {
        return -1;
    }

    while (scan < ir->count && depth > 0) {
        const char *scan_line = ir->lines[scan];

        if (starts_with(scan_line, "switch ")) {
            depth += 1;
            scan += 1U;
            continue;
        }
        if (starts_with(scan_line, "endswitch")) {
            depth -= 1;
            if (depth == 0) {
                break;
            }
            scan += 1U;
            continue;
        }
        if (depth == 1 && starts_with(scan_line, "case ")) {
            char case_label[32];
            const char *case_expr = skip_spaces(scan_line + 5);

            make_switch_label(case_label, sizeof(case_label), switch_id, "case", context->case_count);
            unsigned long long value;
            int arm = backend_is_aarch64(state);
            if (rt_parse_uint(case_expr, &value) ||
                emit_load_immediate_register(state, arm ? "x1" : "%rcx", (long long)value) ||
                (arm ? arm_regs(state, A64_CMP, !narrow, 0, 1, 0, 0) :
                       emit_instruction(state, narrow ? "cmpl %ecx, %eax" : "cmpq %rcx, %rax")) ||
                emit_jump_to_label(state, arm ? "b.eq" : "je", case_label)) return -1;
            context->case_count += 1U;
        } else if (depth == 1 && starts_with(scan_line, "default")) {
            context->has_default = 1;
        }
        scan += 1U;
    }

    if (emit_jump_to_label(state,
                           backend_is_aarch64(state) ? "b" : "jmp",
                           context->has_default ? context->default_label : context->end_label) != 0) {
        return -1;
    }

    state->switch_depth += 1U;
    return 0;
}

static int emit_decl_instruction(BackendState *state, const IrInstruction *op) {
    const char *type_text = op->type;
    const char *name = op->name;
    int is_array;
    int slot_size;
    int pointer_depth;
    int char_based;
    int prefers_word_index;

    is_array = decl_requires_object_storage(type_text);
    slot_size = decl_slot_size(state, type_text);
    pointer_depth = decl_pointer_depth(type_text);
    char_based = decl_char_based(type_text);
    prefers_word_index = should_prefer_word_index(name, type_text);

    if (op->storage == IR_PARAM && text_contains(type_text, "[")) {
        is_array = 0;
        if (pointer_depth == 0) {
            pointer_depth = 1;
        }
        slot_size = backend_stack_slot_size(state);
    }

    if (op->storage == IR_PARAM) {
        const char x86_arg_regs[][5] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
        const char aarch64_arg_regs[][3] = {"x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7"};
        char asm_line[128];
        int index = state->gpr_param_count;
        BackendFunctionName *function_info = lookup_function_info(state, state->current_function);
        int source_param_index = function_returns_object(state, state->current_function) ? state->param_count - 1 : state->param_count;
        int object_by_value_param = is_array && !text_contains(type_text, "[") && pointer_depth == 0;
        int double_param = text_contains(type_text, "double") &&
                   !text_contains(type_text, "*") && !text_contains(type_text, "[");
        int stack_offset = 0;
        int stack_width = 8;
        int small = object_by_value_param ? arm_small_object(state, type_text) : 0;
        if (backend_is_aarch64(state) && arm_neon_type(type_text)) {
            int reg = state->xmm_param_count++;
            ++state->param_count;
            if (reg >= 8) {
                backend_set_error(state->backend, "stack-passed AArch64 vector parameter is not supported");
                return -1;
            }
            if (source_param_index >= 0 && source_param_index < 64 &&
                (function_info->unused_param_mask & (1ULL << source_param_index))) return 0;
            if (allocate_local(state, name, type_text, 16, 1, 0, 0, 1) ||
                emit_local_address(state, state->locals[find_local(state, name)].offset, "x10")) return -1;
            return arm_vector(state, V_STR, reg, 10, 0);
        }
        if (small) {
            int on_stack = index >= 8 || (small > 8 && index == 7);
            if (on_stack) {
                int width = small == 4 && backend_is_darwin(state) ? 4 : 8;
                stack_offset = 16 + arm_stack_slot(&state->stack_arg_bytes, width);
                if (small > 8) state->stack_arg_bytes += small == 12 && backend_is_darwin(state) ? 4 : 8;
                state->gpr_param_count = 8;
            } else state->gpr_param_count += small > 8 ? 2 : 1;
            ++state->param_count;
            if (function_info && source_param_index >= 0 && source_param_index < 64 &&
                (function_info->unused_param_mask & (1ULL << source_param_index))) return 0;
            if (allocate_local(state, name, type_text, small, 1, 0, 0, 1) ||
                emit_local_address(state, state->locals[find_local(state, name)].offset, "x10")) return -1;
            if (on_stack) {
                if (arm_immediate(state, A64_ADD, 1, 9, 29, stack_offset)) return -1;
                if (small == 16)
                    return arm_pair(state, 0, 0, 1, 9, 0, A64_OFFSET) || arm_pair(state, 1, 0, 1, 10, 0, A64_OFFSET) ? -1 : 0;
                int width = small == 4 ? 4 : 8;
                if (arm_memory(state, 0, width, 0, 9, ARM_NO_REG, 0) ||
                    arm_memory(state, 1, width, 0, 10, ARM_NO_REG, 0)) return -1;
                if (small != 12) return 0;
                if (arm_memory(state, 0, 4, 0, 9, ARM_NO_REG, 8)) return -1;
                return arm_memory(state, 1, 4, 0, 10, ARM_NO_REG, 8);
            }
            if (small == 16) return arm_pair(state, 1, index, index + 1, 10, 0, A64_OFFSET);
            if (small == 12 && arm_memory(state, 1, 4, index + 1, 10, ARM_NO_REG, 8)) return -1;
            return arm_memory(state, 1, small == 4 ? 4 : 8, index, 10, ARM_NO_REG, 0);
        }
        if (backend_is_aarch64(state) && (double_param ? state->xmm_param_count : index) >= 8) {
            stack_width = arm_arg_size(state, type_text);
            stack_offset = 16 + arm_stack_slot(&state->stack_arg_bytes, stack_width);
        }

        if (text_contains(type_text, "__int128") && !pointer_depth && !text_contains(type_text, "[")) {
            if (backend_is_aarch64(state) && !backend_is_darwin(state)) index = (index + 1) & ~1;
            if (index + 1 >= backend_register_arg_limit(state)) {
                backend_set_error(state->backend, "stack __int128 parameters are not supported");
                return -1;
            }
            state->gpr_param_count = index + 2;
            ++state->param_count;
            if (function_info && source_param_index >= 0 && source_param_index < 64 &&
                (function_info->unused_param_mask & (1ULL << source_param_index))) return 0;
            if (allocate_local(state, name, type_text, 16, 0, 0, 0, 1)) return -1;
            int offset = state->locals[find_local(state, name)].offset;
            if (backend_is_aarch64(state)) {
                if (emit_local_address(state, offset, "x10")) return -1;
                return arm_pair(state, 1, index, index + 1, 10, 0, A64_OFFSET);
            }
            if (emit_local_address(state, offset, "%r11")) return -1;
            for (int i = 0; i < 2; ++i) {
                rt_copy_string(asm_line, sizeof(asm_line), "movq ");
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), x86_arg_regs[index + i]);
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line),
                               i ? ", 8(%r11)" : ", (%r11)");
                if (emit_instruction(state, asm_line)) return -1;
            }
            return 0;
        }
        if (function_info != 0 && source_param_index >= 0 && source_param_index < 64 &&
            (function_info->unused_param_mask & (1ULL << (unsigned int)source_param_index)) != 0ULL) {
            state->param_count += 1;
            if (double_param) {
                state->xmm_param_count += 1;
            } else {
                state->gpr_param_count += 1;
            }
            return 0;
        }

        if (backend_is_aarch64(state) && (double_param || (stack_offset && !object_by_value_param))) {
            if (allocate_local(state, name, type_text, slot_size, is_array, pointer_depth, char_based, prefers_word_index))
                return -1;
            if (stack_offset) {
                if (arm_memory(state, 0, stack_width, 11, 29, ARM_NO_REG, stack_offset)) return -1;
            } else if (arm_float(state, A64_FROM_DOUBLE, 11, state->xmm_param_count, 0)) return -1;
            if (arm_frame_store(state, 11, state->locals[find_local(state, name)].offset)) return -1;
            if (double_param) ++state->xmm_param_count;
            else ++state->gpr_param_count;
            ++state->param_count;
            return 0;
        }
        if (double_param) {
            int local_index;
            char offset_text[32];

            if (state->xmm_param_count >= 8) {
                backend_set_error(state->backend, "double parameters outside x86-64 XMM registers are not yet supported");
                return -1;
            }
            if (allocate_local(state, name, type_text, slot_size, is_array, pointer_depth, char_based, prefers_word_index) != 0) {
                return -1;
            }
            local_index = find_local(state, name);
            rt_unsigned_to_string((unsigned long long)state->locals[local_index].offset, offset_text, sizeof(offset_text));
            rt_copy_string(asm_line, sizeof(asm_line), "movq %xmm0, %rax");
            asm_line[9] = (char)('0' + state->xmm_param_count);
            if (emit_instruction(state, asm_line) != 0) {
                return -1;
            }
            rt_copy_string(asm_line, sizeof(asm_line), "movq %rax, -");
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), offset_text);
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp)");
            if (emit_instruction(state, asm_line) != 0) {
                return -1;
            }
            state->param_count += 1;
            state->xmm_param_count += 1;
            return 0;
        }

        if (!object_by_value_param &&
            function_info != 0 && source_param_index >= 0 && source_param_index < 64 &&
            index < backend_register_arg_limit(state) &&
            (function_info->cached_param_mask & (1ULL << (unsigned int)source_param_index)) != 0ULL) {
            if (backend_is_aarch64(state)) {
                int slot = function_info->arm_param_regs[index];
                ++state->param_count;
                ++state->gpr_param_count;
                if (allocate_cached_local(state, name, type_text, pointer_depth, char_based, prefers_word_index, slot))
                    return -1;
                return arm_copy_scalar(state, arm_cached_reg(state, slot), aarch64_arg_regs[index],
                                       pointer_depth ? 0 : type_access_size(type_text, 1));
            }
            const char *cached_reg = backend_x86_cached_register_name(state->cached_param_count);

            if (cached_reg == 0 ||
                allocate_cached_local(state, name, type_text, pointer_depth, char_based, prefers_word_index, state->cached_param_count) != 0) {
                return -1;
            }
            rt_copy_string(asm_line, sizeof(asm_line), "movq ");
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), x86_arg_regs[index]);
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), ", ");
            rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), cached_reg);
            if (emit_instruction(state, asm_line) != 0) {
                return -1;
            }
            state->cached_param_count += 1;
            state->param_count += 1;
            state->gpr_param_count += 1;
            return 0;
        }

        if (object_by_value_param) {
            int max_register_params = backend_register_arg_limit(state);
            int local_index;
            char offset_text[32];

            if (backend_is_aarch64(state)
                    ? allocate_indirect_object_local(state, name, type_text, slot_size, char_based, prefers_word_index)
                    : allocate_local(state, name, type_text, slot_size, 1, 0, char_based, prefers_word_index)) {
                return -1;
            }
            local_index = find_local(state, name);
            if (backend_is_aarch64(state)) {
                if (index >= max_register_params &&
                    arm_memory(state, 0, 8, 0, 29, ARM_NO_REG, stack_offset)) return -1;
                ++state->param_count;
                ++state->gpr_param_count;
                return arm_frame_store(state, index < max_register_params ? index : 0, state->locals[local_index].offset);
            }
            rt_unsigned_to_string((unsigned long long)state->locals[local_index].offset, offset_text, sizeof(offset_text));
            {
                if (index < max_register_params) {
                    rt_copy_string(asm_line, sizeof(asm_line), "movq ");
                    rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), x86_arg_regs[index]);
                    rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), ", %rax");
                    if (emit_instruction(state, asm_line)) return -1;
                } else {
                    unsigned long long stack_offset = 16ULL + (unsigned long long)(index - max_register_params) * 8ULL;
                    char stack_text[32];
                    rt_unsigned_to_string(stack_offset, stack_text, sizeof(stack_text));
                    rt_copy_string(asm_line, sizeof(asm_line), "movq ");
                    rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), stack_text);
                    rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp), %rax");
                    if (emit_instruction(state, asm_line) != 0) {
                        return -1;
                    }
                }
                {
                    /* Preserve arguments whose declarations have not been lowered yet. */
                    int bytes = lookup_aggregate_size(state, type_text);
                    if (bytes <= 0 || bytes > slot_size) {
                        backend_set_error(state->backend, "unknown by-value parameter layout");
                        return -1;
                    }
                    if (emit_instruction(state, "pushq %rcx") || emit_instruction(state, "pushq %rsi") ||
                        emit_instruction(state, "pushq %rdi") || emit_instruction(state, "movq %rax, %rsi") ||
                        emit_local_address(state, state->locals[local_index].offset, "%rdi") ||
                        emit_load_immediate_register(state, "%rcx", bytes) || emit_instruction(state, "rep movsb") ||
                        emit_instruction(state, "popq %rdi") || emit_instruction(state, "popq %rsi")) return -1;
                    rt_copy_string(asm_line, sizeof(asm_line), "popq %rcx");
                }
                if (emit_instruction(state, asm_line) != 0) {
                    return -1;
                }
                state->param_count += 1;
                state->gpr_param_count += 1;
                return 0;
            }
        }

        if (allocate_local(state, name, type_text, slot_size, is_array, pointer_depth, char_based, prefers_word_index) != 0) {
            return -1;
        }
        {
            int local_index = find_local(state, name);
            int max_register_params = backend_register_arg_limit(state);
            char offset_text[32];
            if (backend_is_aarch64(state)) {
                ++state->param_count;
                ++state->gpr_param_count;
                return arm_frame_store(state, index, state->locals[local_index].offset);
            }
            rt_unsigned_to_string((unsigned long long)state->locals[local_index].offset, offset_text, sizeof(offset_text));
            if (index < max_register_params) {
                rt_copy_string(asm_line, sizeof(asm_line), "movq ");
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), x86_arg_regs[index]);
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), ", -");
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), offset_text);
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp)");
            } else {
                unsigned long long stack_offset = 16ULL + (unsigned long long)(index - max_register_params) * 8ULL;
                char stack_text[32];
                rt_unsigned_to_string(stack_offset, stack_text, sizeof(stack_text));
                rt_copy_string(asm_line, sizeof(asm_line), "movq ");
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), stack_text);
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp), %rax");
                if (emit_instruction(state, asm_line) != 0) {
                    return -1;
                }
                rt_copy_string(asm_line, sizeof(asm_line), "movq %rax, -");
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), offset_text);
                rt_copy_string(asm_line + rt_strlen(asm_line), sizeof(asm_line) - rt_strlen(asm_line), "(%rbp)");
            }
            if (emit_instruction(state, asm_line) != 0) {
                return -1;
            }
        }
        state->param_count += 1;
        state->gpr_param_count += 1;
        return 0;
    }

    if (op->storage == IR_LOCAL) {
        int local_decl_index = state->local_decl_count;
        BackendFunctionName *function_info = lookup_function_info(state, state->current_function);

        state->local_decl_count += 1;
        if (function_info != 0 && local_decl_index >= 0 && local_decl_index < 64 &&
            (function_info->cached_local_mask & (1ULL << (unsigned int)local_decl_index)) != 0ULL) {
            int cached_register = backend_is_aarch64(state) ? function_info->arm_local_regs[local_decl_index] :
                                  function_info->cached_param_count + state->cached_local_count;
            const char *cached_reg = backend_is_aarch64(state) ? arm_cached_reg(state, cached_register) :
                                     backend_x86_cached_register_name(cached_register);

            if (cached_reg == 0 ||
                allocate_cached_local(state, name, type_text, pointer_depth, char_based, prefers_word_index, cached_register) != 0) {
                return -1;
            }
            state->cached_local_count += 1;
            return 0;
        }
        return allocate_local(state, name, type_text, slot_size, is_array, pointer_depth, char_based, prefers_word_index);
    }
    if (op->storage == IR_STATIC_LOCAL) {
        char static_symbol[COMPILER_IR_NAME_CAPACITY];
        build_static_local_symbol_name(state, state->current_function, name, static_symbol, sizeof(static_symbol));
        int global = find_global(state, static_symbol);
        if (global >= 0) {
            type_text = state->globals[global].type_text;
            slot_size = decl_slot_size(state, type_text);
        }
        return allocate_static_local(state, name, static_symbol, type_text, slot_size, is_array, pointer_depth, char_based, prefers_word_index);
    }

    return 0;
}

void compiler_backend_init(CompilerBackend *backend, CompilerTarget target, int function_sections, int data_sections) {
    rt_memset(backend, 0, sizeof(*backend));
    backend->target = target;
    backend->function_sections = function_sections;
    backend->data_sections = data_sections;
}

typedef struct {
    size_t latch;
    size_t early_step;
    const char *test;
    char body[COMPILER_IR_NAME_CAPACITY];
    IrRange condition;
} ArmLoop;

static int emit_label(BackendState *state, const char *name) {
    char line[96];
    write_label_name(state, line, sizeof(line), name);
    rt_copy_string(line + rt_strlen(line), sizeof(line) - rt_strlen(line), ":");
    backend_invalidate_block_cache(state);
    return emit_line(state, line);
}

/* Rotate a short counted loop to one conditional backedge. Keep the
   original test label as the entry/continue target, including zero trips. */
static int arm_begin_loop(BackendState *state, size_t i, ArmLoop *loop) {
    const CompilerIr *ir = state->ir;
    const IrInstruction *header = &ir->instructions[i];
    const char *test = header->name;
    if (loop->latch || i + 3 >= ir->count ||
        (!starts_with(test, "for") && !starts_with(test, "while")) ||
        header[1].op != IR_BRANCH) return 0;
    const char *exit = header[1].name;
    size_t j = i + 2;
    int depth = 0;
    for (; j + 1 < ir->count && j - i <= 32; ++j) {
        const char *line = ir->lines[j];
        if (starts_with(line, "decl ") || starts_with(line, "endfunc ") || starts_with(line, "switch ")) return 0;
        if (starts_with(line, "scope-enter")) ++depth;
        if (starts_with(line, "scope-exit") && --depth < 0) return 0;
        if (!depth && starts_with(line, "jump ") && names_equal(line + 5, test) &&
            starts_with(ir->lines[j+1], "label ") && names_equal(ir->lines[j+1] + 6, exit)) break;
    }
    if (j + 1 >= ir->count || j - i > 32) return 0;
    loop->condition.first = header[1].operands;
    loop->condition.stop = 0;
    if (!arm_try_scalar(state, loop->condition, 0, test, ARM_TEST_ONLY)) return 0;
    /* In a first-match scan the common path goes back to the increment.
       Put it before the test to avoid taking two branches on every miss. */
    if (j == i + 6 && starts_with(ir->lines[i+2], "brfalse ") &&
        starts_with(ir->lines[i+3], "ret ") && starts_with(ir->lines[i+4], "label ") &&
        starts_with(ir->lines[i+5], "eval ")) {
        const char *miss = header[2].name;
        IrRange step = {header[5].operands, 0};
        if (names_equal(miss, header[4].name)) {
            if (!(ir->disabled_optimizations & COMPILER_DISABLE_VECTORIZE) &&
                arm_scan_loop(state, i + 2, j, test) < 0) return -1;
            if (arm_branch(state, A64_ALWAYS, test) || emit_label(state, miss)) return -1;
            int handled = arm_try_scalar(state, step, 0, 0, ARM_DISCARD);
            if (handled < 0 || (!handled && emit_expression_range(state, step)) || emit_label(state, test) ||
                arm_try_scalar(state, loop->condition, 0, exit, ARM_VALUE) != 1) return -1;
            loop->early_step = i + 4;
            return 1;
        }
    }
    int complete = arm_vector_loop(state, i + 2, j, test);
    if (complete < 0) return -1;
    if (complete) return (int)(j - i);
    loop->latch = j;
    loop->test = test;
    rt_copy_string(loop->body, sizeof(loop->body), "body_");
    rt_unsigned_to_string(i, loop->body + 5, sizeof(loop->body) - 5);
    return arm_branch(state, A64_ALWAYS, test) || emit_label(state, loop->body) ? -1 : 1;
}

static int emit_unit(CompilerBackend *backend, const CompilerIr *ir, int fd, RtArena *literals) {
    static BackendState state;
    ArmLoop loop;
    loop.latch = 0;
    loop.early_step = 0;
    size_t i;

    rt_memset(&state, 0, (size_t)((unsigned char *)state.functions - (unsigned char *)&state));
    state.backend = backend;
    state.ir = ir;
    state.literals = literals;
    tool_output_buffer_init(&state.output, fd);
    state.block_cache_local = -1;
    state.current_ir_index = -1;

    if (ir->count && !ir->instructions) {
        backend_set_error(backend, "expected finalized IR");
        return -1;
    }
    if (backend_is_aarch64(&state) && ir->count) {
        state.arm_dead_stores = rt_arena_alloc(literals, ir->count);
        if (!state.arm_dead_stores) {
            backend_set_error(backend, "out of memory tracking AArch64 stores");
            return -1;
        }
        rt_memset(state.arm_dead_stores, 0, ir->count);
    }
    if (prescan_ir(&state, ir) != 0) {
        return -1;
    }
    if ((backend->function_sections || backend->data_sections) &&
        backend_supports_subsections_via_symbols(&state) &&
        emit_line(&state, ".subsections_via_symbols") != 0) {
        backend_set_error(backend, "failed to enable Mach-O dead-strip subsections");
        return -1;
    }
    if (emit_globals(&state) != 0) {
        return -1;
    }

    for (i = 0; i < ir->count; ++i) {
        const char *line = ir->lines[i];
        const IrInstruction *op = &ir->instructions[i];
        if (state.arm_temp_depth > 0) {
            backend_set_error_with_line(backend, "unbalanced AArch64 expression", ir->lines[state.current_ir_index]);
            return -1;
        }
        state.current_ir_index = (int)i;
        if (state.arm_dead_stores && state.arm_dead_stores[i]) continue;
        IrRange range = {ir->instructions[i].operands, 0};
        if (loop.early_step && i == loop.early_step) {
            i += 2;
            loop.early_step = 0;
            continue;
        }

        if (starts_with(line, "typedef ")) {
            if (state.alias_count >= COMPILER_MAX_SYMBOLS) {
                backend_set_error(backend, "too many type aliases");
                return -1;
            }
            state.aliases[state.alias_count++] = line + 8;
            continue;
        }
        if (starts_with(line, "func ")) {
            if (begin_function(&state, op->name) != 0) {
                return -1;
            }
            backend_invalidate_block_cache(&state);
            continue;
        }

        if (starts_with(line, "endfunc ")) {
            size_t prev = i;
            while (prev && starts_with(ir->lines[prev - 1], "scope-exit")) --prev;
            if (state.in_function &&
                !(prev && starts_with(ir->lines[prev - 1], "ret")) &&
                emit_function_return(&state) != 0) {
                return -1;
            }
            end_function(&state);
            continue;
        }

        if (!state.in_function) {
            continue;
        }

        if (op->op == IR_ENTER) {
            if (enter_local_scope(&state) != 0) {
                return -1;
            }
            continue;
        }

        if (op->op == IR_EXIT) {
            exit_local_scope(&state);
            continue;
        }

        if (op->op == IR_DECL) {
            if (emit_decl_instruction(&state, op) != 0) {
                return -1;
            }
            continue;
        }

        if (backend_is_aarch64(&state) && (op->op == IR_STORE || op->op == IR_EVAL) &&
            op->calls && (text_contains(op->expression, "__builtin_neon_") ||
                          (op->op == IR_STORE && arm_neon_type(lookup_name_type_text(&state, op->name))))) {
            int handled = arm_neon_statement(&state, op);
            if (handled < 0) {
                backend_set_error_with_line(backend, "invalid AArch64 vector expression", line);
                return -1;
            }
            if (handled) continue;
        }

        if (op->op == IR_STORE) {
            const char *name = op->name;
            const char *expr = op->expression;

            const char *store_type = lookup_name_type_text(&state, name);
            if (backend_is_aarch64(&state) && !names_equal(store_type, "_Bool") && !names_equal(store_type, "double")) {
                int handled = arm_try_scalar(&state, range, name, 0, ARM_VALUE);
                if (handled < 0) return -1;
                if (handled) continue;
            }
            {
                int array_word_index = 0;
                int local_index = find_local(&state, name);
                int global_index = find_global(&state, name);

                if (local_index >= 0) {
                    maybe_apply_array_initializer_length(&state, state.locals[local_index].type_text,
                                                         sizeof(state.locals[local_index].type_text),
                                                         expr);
                    state.locals[local_index].stack_bytes = decl_slot_size(&state, state.locals[local_index].type_text);
                }
                if (global_index >= 0) {
                    maybe_apply_array_initializer_length(&state, state.globals[global_index].type_text,
                                                         sizeof(state.globals[global_index].type_text),
                                                         expr);
                }

                int is_array_target = lookup_array_storage(&state, name, &array_word_index);
                const char *target_type = lookup_name_type_text(&state, name);
                const char *target_base = skip_spaces(target_type);
                int is_aggregate_target =
                    decl_requires_object_storage(target_base) &&
                    !text_contains(target_base, "[") &&
                    (starts_with(target_base, "struct:") || starts_with(target_base, "union:"));

                if (*expr == '{') {
                    if (is_aggregate_target) {
                        if (emit_object_initializer_store(&state, name, expr) != 0) {
                            backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                            return -1;
                        }
                    } else if (is_array_target) {
                        if (emit_array_initializer_store(&state, name, expr) != 0) {
                            backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                            return -1;
                        }
                    } else {
                        if (emit_object_initializer_store(&state, name, expr) != 0) {
                            backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                            return -1;
                        }
                    }
                    continue;
                }
                if (*expr == '"' && is_array_target) {
                    if (emit_array_initializer_store(&state, name, expr) != 0) {
                        backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                        return -1;
                    }
                    continue;
                }
                if (is_array_target || is_aggregate_target) {
                    if (emit_object_copy_store(&state, name, expr) != 0) {
                        backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                        return -1;
                    }
                    continue;
                }
            }
            {
                int u128_store = emit_u128_store_expression(&state, name, expr);
                if (u128_store < 0) {
                    backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                    return -1;
                }
                if (u128_store > 0) {
                    continue;
                }
            }
            if (emit_converted_expression(&state, expr, store_type) != 0 || emit_store_name(&state, name) != 0) {
                backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                return -1;
            }
            continue;
        }

        if (op->op == IR_EVAL) {
            if (is_void_discard_identifier_expr(op->expression) && !compiler_ir_mentions_volatile(ir, line)) {
                continue;
            }
            if (backend_is_aarch64(&state)) {
                int scheduled = arm_schedule_loads(&state, i);
                if (scheduled < 0) return -1;
                if (scheduled) {
                    i += (size_t)scheduled - 1;
                    continue;
                }
                int handled = arm_try_scalar(&state, range, 0, 0, ARM_DISCARD);
                if (handled < 0) return -1;
                if (handled) continue;
            }
            {
                int u128_eval = emit_u128_eval_expression(&state, op->expression);
                if (u128_eval < 0) {
                    backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                    return -1;
                }
                if (u128_eval > 0) {
                    continue;
                }
            }
            if (emit_expression(&state, op->expression) != 0) {
                backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                return -1;
            }
            continue;
        }

        if (starts_with(line, "asm-memory")) {
            if (!backend_is_aarch64(&state)) {
                backend_set_error(backend, "vector load inline asm requires AArch64");
                return -1;
            }
            arm_forget_values(&state);
            continue;
        }
        if (starts_with(line, "asm-yield")) {
            if (!backend_is_aarch64(&state)) {
                backend_set_error(backend, "yield inline asm requires AArch64");
                return -1;
            }
            if (arm_fixed(&state, 0xd503203fU, "yield")) return -1;
            continue;
        }
        if (starts_with(line, "asm-pause")) {
            backend_invalidate_block_cache(&state);
            if (backend_is_aarch64(&state)) {
                backend_set_error(backend, "pause inline asm is only supported on x86_64");
                return -1;
            }
            if (emit_instruction(&state, "pause") != 0) return -1;
            continue;
        }

        if (starts_with(line, "asm-syscall")) {
            backend_invalidate_block_cache(&state);
            if (emit_x86_64_syscall_inline_asm(&state) != 0) {
                backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                return -1;
            }
            backend_invalidate_block_cache(&state);
            continue;
        }

        if (op->op == IR_RETURN) {
            const char *expr = op->expression ? op->expression : "";
            int normalized = 0;
            if (backend_is_aarch64(&state) && arm_neon_type(function_return_type(&state, state.current_function))) {
                ExprParser p;
                expr_begin_range(&p, &state, range);
                if (arm_neon_value(&p, 16) || p.current.kind != EXPR_TOKEN_EOF ||
                    arm_vector(&state, V_ORR, 0, 16, 16)) {
                    backend_set_error_with_line(backend, "invalid AArch64 vector return", line);
                    return -1;
                }
            } else if (function_returns_object(&state, state.current_function)) {
                if (expr[0] != '\0') {
                    const char *return_type = function_return_type(&state, state.current_function);
                    int return_bytes = decl_slot_size(&state, return_type);
                    if (emit_object_copy_to_pointer_name(&state, "__retbuf", expr, return_bytes) != 0) {
                        if (emit_object_copy_store(&state, "__retobj", expr) != 0) {
                            backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                            return -1;
                        }
                        if (emit_copy_name_to_pointer_name(&state, "__retobj", "__retbuf") != 0) {
                            return -1;
                        }
                    }
                } else if (emit_copy_name_to_pointer_name(&state, "__retobj", "__retbuf") != 0) {
                    return -1;
                }
                int bytes = arm_small_object(&state, function_return_type(&state, state.current_function));
                if (bytes && (emit_address_of_name(&state, "__retobj") || arm_load_object(&state, bytes))) return -1;
            } else if (expr[0] == '\0') {
                if (emit_load_immediate(&state, 0) != 0) {
                    return -1;
                }
            } else {
                const char *type = function_return_type(&state, state.current_function);
                int handled = backend_is_aarch64(&state) && !names_equal(type, "double") && !names_equal(type, "_Bool")
                    ? arm_try_scalar(&state, range, 0, 0, ARM_VALUE) : 0;
                if (handled < 0 || (!handled && emit_converted_expression(&state, expr, type))) return -1;
                normalized = handled == 2;
            }
            backend_invalidate_block_cache(&state);
            if (!normalized && !function_returns_object(&state, state.current_function) &&
                emit_normalize_integer_return(&state) != 0) {
                return -1;
            }
            if (names_equal(function_return_type(&state, state.current_function), "double") &&
                (backend_is_aarch64(&state) ? arm_float(&state, A64_TO_DOUBLE, 0, 0, 0) :
                 emit_instruction(&state, "movq %rax, %xmm0")) != 0) {
                return -1;
            }
            if (emit_function_return(&state) != 0) {
                return -1;
            }
            continue;
        }

        if (starts_with(line, "switch ")) {
            backend_invalidate_block_cache(&state);
            if (emit_switch_dispatch(&state, ir, i, op->expression) != 0) {
                backend_set_error_with_line(backend, compiler_backend_error_message(backend), line);
                return -1;
            }
            continue;
        }

        if (starts_with(line, "case ")) {
            if (state.switch_depth > 0) {
                BackendSwitchContext *context = &state.switch_stack[state.switch_depth - 1U];
                char asm_label[96];
                char case_label[32];

                make_switch_label(case_label,
                                  sizeof(case_label),
                                  context->switch_id,
                                  "case",
                                  context->next_case_index);
                context->next_case_index += 1U;
                write_label_name(&state, asm_label, sizeof(asm_label), case_label);
                rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
                backend_invalidate_block_cache(&state);
                if (emit_line(&state, asm_label) != 0) {
                    backend_set_error(state.backend, "failed to emit switch case label");
                    return -1;
                }
            }
            continue;
        }

        if (starts_with(line, "default")) {
            if (state.switch_depth > 0) {
                BackendSwitchContext *context = &state.switch_stack[state.switch_depth - 1U];
                char asm_label[96];

                write_label_name(&state, asm_label, sizeof(asm_label), context->default_label);
                rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
                backend_invalidate_block_cache(&state);
                if (emit_line(&state, asm_label) != 0) {
                    backend_set_error(state.backend, "failed to emit switch default label");
                    return -1;
                }
            }
            continue;
        }

        if (starts_with(line, "endswitch")) {
            if (state.switch_depth > 0) {
                BackendSwitchContext *context = &state.switch_stack[state.switch_depth - 1U];
                char asm_label[96];

                write_label_name(&state, asm_label, sizeof(asm_label), context->end_label);
                rt_copy_string(asm_label + rt_strlen(asm_label), sizeof(asm_label) - rt_strlen(asm_label), ":");
                backend_invalidate_block_cache(&state);
                if (emit_line(&state, asm_label) != 0) {
                    backend_set_error(state.backend, "failed to emit switch end label");
                    return -1;
                }
                state.switch_depth -= 1U;
            }
            continue;
        }

        if (op->op == IR_BRANCH) {
            const char *label = op->name;
            if (backend_is_aarch64(&state)) {
                if (i + 2 < ir->count && starts_with(ir->lines[i+1], "eval ++") &&
                    starts_with(ir->lines[i+2], "label ") && names_equal(ir->lines[i+2] + 6, label)) {
                    int merged = arm_try_scalar(&state, range, skip_spaces(ir->lines[i+1] + 7), 0, ARM_INCREMENT);
                    if (merged < 0) return -1;
                    if (merged) { ++i; continue; }
                }
            }
            if (emit_branch_false(&state, op->operands, label) != 0) {
                return -1;
            }
            continue;
        }

        if (op->op == IR_JUMP) {
            char asm_label[96];
            if (loop.latch && loop.latch == i) {
                if (emit_label(&state, loop.test) ||
                    arm_try_scalar(&state, loop.condition, 0, loop.body, ARM_BACKEDGE) != 1) {
                    backend_set_error(backend, "failed to lower AArch64 loop test");
                    return -1;
                }
                loop.latch = 0;
                continue;
            }
            rt_copy_string(asm_label, sizeof(asm_label), backend_is_aarch64(&state) ? "b" : "jmp");
            if (emit_jump_to_label(&state, asm_label, line + 5) != 0) {
                return -1;
            }
            backend_invalidate_block_cache(&state);
            continue;
        }

        if (op->op == IR_LABEL) {
            if (backend_is_aarch64(&state)) {
                int rotated = arm_begin_loop(&state, i, &loop);
                if (rotated < 0) return -1;
                if (rotated) { i += (size_t)rotated; continue; }
            }
            if (emit_label(&state, line + 6) != 0) {
                backend_set_error(backend, "failed to emit branch label");
                return -1;
            }
            continue;
        }
    }

    if (emit_string_literals(&state) != 0) {
        return -1;
    }
    if (!backend->object_line && tool_output_buffer_flush(&state.output)) {
        backend_set_error(backend, "failed to flush assembly output");
        return -1;
    }

    return 0;
}

int compiler_backend_emit_assembly(CompilerBackend *backend, const CompilerIr *ir, int fd) {
    RtArena literals;
    rt_arena_init(&literals, 16384);
    int status = emit_unit(backend, ir, fd, &literals);
    rt_arena_destroy(&literals);
    return status;
}

const char *compiler_backend_error_message(const CompilerBackend *backend) {
    return backend->error_message;
}
