.global _start
.global __newos_environ
.bss
.balign 8
__newos_environ:
    .zero 8
.extern __newos_stack_guard_init
.text
_start:
    ldr x0, [sp]
    add x2, sp, x0, lsl #3
    add x2, x2, #16
    adrp x3, __newos_environ
    str x2, [x3, :lo12:__newos_environ]
    add x1, sp, #8
    bl __newos_stack_guard_init
    ldr x0, [sp]
    add x1, sp, #8
    bl main
    mov x8, #93
    svc #0
