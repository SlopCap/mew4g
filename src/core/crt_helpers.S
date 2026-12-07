    /* x87 float-to-signed-64-bit helpers imported from msvcrt.dll.
     *
     * Called by code compiled with MSVC when a floating point value is
     * converted to a 64-bit integer. The value is on st(0); the result is
     * returned in edx:eax and the x87 register is popped. MSVC truncates
     * toward zero, so swap in a control word with rounding mode 11.
     */
    .text
    .globl mew4g_ftol2
    .type mew4g_ftol2, @function
    .globl mew4g_ftol2_sse
    .type mew4g_ftol2_sse, @function
mew4g_ftol2:
mew4g_ftol2_sse:
    push %ebp
    mov %esp, %ebp
    sub $16, %esp
    fnstcw -4(%ebp)
    movzwl -4(%ebp), %eax
    orl $0x0c00, %eax           /* RC = truncate */
    movw %ax, -8(%ebp)
    fldcw -8(%ebp)
    fistpq -16(%ebp)
    fldcw -4(%ebp)
    movl -16(%ebp), %eax
    movl -12(%ebp), %edx
    leave
    ret
    .size mew4g_ftol2, .-mew4g_ftol2
    .size mew4g_ftol2_sse, .-mew4g_ftol2_sse

    .section .note.GNU-stack,"",@progbits
