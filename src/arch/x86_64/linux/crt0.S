.global _start
.global __newos_start_main
.global __newos_environ
.section .bss.__newos_environ,"aw",@nobits
.balign 8
__newos_environ:
    .zero 8
#ifndef NEWOS_DISABLE_STACK_GUARD_INIT
.extern __newos_stack_guard_init
#endif
.section .text._start,"ax",@progbits
_start:
    mov (%rsp), %rax
    lea 16(%rsp,%rax,8), %rax
    mov %rax, __newos_environ(%rip)
    jmp __newos_start_main
.text
__newos_start_main:
#ifndef NEWOS_DISABLE_STACK_GUARD_INIT
    mov (%rsp), %rdi
    lea 8(%rsp), %rsi
    call __newos_stack_guard_init
#endif
    mov (%rsp), %rdi
    lea 8(%rsp), %rsi
    call main
    mov %eax, %edi
    mov $60, %eax
    syscall
