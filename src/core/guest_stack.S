    /* Run `fn(arg)` on a different stack, then restore the caller's stack.
     * Used to execute guest code on the Win32 thread stack while the host
     * frame (SDL/glibc called us) keeps its own stack. */
    .text
    .globl mew4g_call_on_stack
    .type mew4g_call_on_stack, @function
mew4g_call_on_stack:
    push %ebp
    mov %esp, %ebp
    push %ebx
    push %esi
    push %edi
    mov 8(%ebp), %esp
    and $-16, %esp
    sub $12, %esp
    push 16(%ebp)               /* arg */
    call *12(%ebp)              /* fn */
    lea -12(%ebp), %esp
    pop %edi
    pop %esi
    pop %ebx
    pop %ebp
    ret
    .size mew4g_call_on_stack, .-mew4g_call_on_stack
    .section .note.GNU-stack,"",@progbits
