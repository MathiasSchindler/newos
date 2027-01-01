#ifndef NEWOS_COMPILER_IR_H
#define NEWOS_COMPILER_IR_H

#include <stddef.h>

#include "semantic.h"
#include "runtime.h"

#define COMPILER_IR_LINE_CAPACITY 8192
#define COMPILER_IR_NAME_CAPACITY 64

typedef struct {
    RtArena storage;
    char **lines;
    struct IrInstruction *instructions;
    size_t count;
    size_t capacity;
    unsigned int temp_counter;
    unsigned int label_counter;
    unsigned int disabled_optimizations;
    unsigned long long volatile_names[64];
    unsigned long long volatile_members[64];
    char error_message[COMPILER_ERROR_CAPACITY];
} CompilerIr;

void compiler_ir_init(CompilerIr *ir);
void compiler_ir_reset(CompilerIr *ir);
void compiler_ir_mark_volatile(CompilerIr *ir, const char *name);
void compiler_ir_mark_volatile_member(CompilerIr *ir, const char *name);
int compiler_ir_volatile_object(const CompilerIr *ir, const char *name);
int compiler_ir_mentions_volatile(const CompilerIr *ir, const char *text);
void compiler_ir_destroy(CompilerIr *ir);
int compiler_ir_make_label(CompilerIr *ir, const char *prefix, char *buffer, size_t buffer_size);
enum {
    COMPILER_DISABLE_INLINE = 1,
    COMPILER_DISABLE_PROPAGATION = 2,
    COMPILER_DISABLE_VECTORIZE = 4
};
int compiler_ir_optimize(CompilerIr *ir, unsigned int disabled);
int compiler_ir_emit_function_begin(CompilerIr *ir, const char *name, const CompilerType *type);
int compiler_ir_emit_function_end(CompilerIr *ir, const char *name);
int compiler_ir_emit_constant(CompilerIr *ir, const char *name, long long value);
int compiler_ir_emit_typedef(CompilerIr *ir, const char *name, const CompilerType *type);
int compiler_ir_emit_decl(CompilerIr *ir, const char *storage, int is_function, const CompilerType *type, const char *name);
int compiler_ir_emit_assign(CompilerIr *ir, const char *name, const char *expr);
int compiler_ir_emit_initializer(CompilerIr *ir, const char *name, const char *expr);
int compiler_ir_emit_eval(CompilerIr *ir, const char *expr);
int compiler_ir_emit_return(CompilerIr *ir, const char *expr);
int compiler_ir_emit_branch_zero(CompilerIr *ir, const char *expr, const char *label);
int compiler_ir_emit_jump(CompilerIr *ir, const char *label);
int compiler_ir_emit_label(CompilerIr *ir, const char *label);
int compiler_ir_emit_case(CompilerIr *ir, const char *expr);
int compiler_ir_emit_default(CompilerIr *ir);
int compiler_ir_emit_note(CompilerIr *ir, const char *keyword, const char *detail);
int compiler_ir_write_dump(const CompilerIr *ir, int fd);
const char *compiler_ir_error_message(const CompilerIr *ir);

#endif
