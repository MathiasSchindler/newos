#ifndef NEWOS_COMPILER_BACKEND_H
#define NEWOS_COMPILER_BACKEND_H

#include "compiler.h"
#include "ir.h"
#include "targets/target_info.h"

typedef enum {
    ARM_FIX_NONE, ARM_FIX_BRANCH19, ARM_FIX_BRANCH26, ARM_FIX_PAGE,
    ARM_FIX_PAGEOFF, ARM_FIX_GOT, ARM_FIX_GOTOFF, ARM_FIX_CALL
} ArmFixup;

typedef struct {
    CompilerTarget target;
    int function_sections;
    int data_sections;
    int (*object_line)(void *context, const char *line);
    int (*arm_word)(void *context, unsigned int word, ArmFixup fixup, const char *symbol);
    void *object_context;
    char error_message[COMPILER_ERROR_CAPACITY];
} CompilerBackend;

void compiler_backend_init(CompilerBackend *backend, CompilerTarget target, int function_sections, int data_sections);
int compiler_backend_emit_assembly(CompilerBackend *backend, const CompilerIr *ir, int fd);
const char *compiler_backend_error_message(const CompilerBackend *backend);

#endif
