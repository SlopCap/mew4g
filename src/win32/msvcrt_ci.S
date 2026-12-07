/* MSVC inline floating-point helpers (_CI*).
 *
 * These are not ordinary cdecl functions. The compiler leaves the argument(s)
 * in st(0)/st(1) and expects the result in st(0), with the x87 stack depth
 * unchanged: `fld1; call _CIatan` computes atan(1). Reading a cdecl double
 * argument from the CPU stack instead produced garbage, and d3dx9's static
 * initializers eventually jumped to a null pointer.
 *
 * Each stub drops the input(s) from the x87 stack, calls the matching libm
 * helper with normal cdecl arguments, and leaves the result in st(0). The
 * stack adjustment keeps the call site 16-byte aligned for SSE-using libm.
 */

    .text

/* One argument, st(0) -> st(0). Preserves all GP registers and aligns esp to 16. */
.macro CI1 name, target
    .globl \name
    .type \name, @function
\name:
    pushl %ebp
    movl %esp, %ebp
    pushl %eax
    pushl %ecx
    pushl %edx
    andl $-16, %esp
    subl $16, %esp
    fstpl (%esp)
    call \target
    leal -12(%ebp), %esp
    popl %edx
    popl %ecx
    popl %eax
    popl %ebp
    ret
    .size \name, .-\name
.endm

/* Two arguments: st(0) is the second C argument, st(1) the first. */
.macro CI2 name, target
    .globl \name
    .type \name, @function
\name:
    pushl %ebp
    movl %esp, %ebp
    pushl %eax
    pushl %ecx
    pushl %edx
    andl $-16, %esp
    subl $16, %esp
    fstpl 8(%esp)
    fstpl (%esp)
    call \target
    leal -12(%ebp), %esp
    popl %edx
    popl %ecx
    popl %eax
    popl %ebp
    ret
    .size \name, .-\name
.endm

    CI1 msvcrt_CIatan,  msvcrt_ci_atan
    CI1 msvcrt_CIcos,   msvcrt_ci_cos
    CI1 msvcrt_CIasin,  msvcrt_ci_asin
    CI1 msvcrt_CIsin,   msvcrt_ci_sin
    CI1 msvcrt_CIacos,  msvcrt_ci_acos
    CI1 msvcrt_CIsqrt,  msvcrt_ci_sqrt
    CI1 msvcrt_CIcosh,  msvcrt_ci_cosh
    CI1 msvcrt_CIexp,   msvcrt_ci_exp
    CI1 msvcrt_CIsinh,  msvcrt_ci_sinh
    CI1 msvcrt_CItan,   msvcrt_ci_tan
    CI1 msvcrt_CItanh,  msvcrt_ci_tanh
    CI1 msvcrt_CIlog,   msvcrt_ci_log

    CI2 msvcrt_CIatan2, msvcrt_ci_atan2
    CI2 msvcrt_CIfmod,  msvcrt_ci_fmod
    CI2 msvcrt_CIpow,   msvcrt_ci_pow

/* MSVC SSE2 precise math helpers (_libm_sse2_*_precise):
 * One-arg takes double in xmm0 and returns double in xmm0.
 * Two-arg takes (xmm0, xmm1) and returns double in xmm0.
 * Preserves eax/ecx/edx across the call. */
.macro SSE2_1 name, target
    .globl \name
    .type \name, @function
\name:
    pushl %ebp
    movl %esp, %ebp
    pushl %eax
    pushl %ecx
    pushl %edx
    andl $-16, %esp
    subl $16, %esp
    movsd %xmm0, (%esp)
    call \target
    fstpl (%esp)
    movsd (%esp), %xmm0
    leal -12(%ebp), %esp
    popl %edx
    popl %ecx
    popl %eax
    popl %ebp
    ret
    .size \name, .-\name
.endm

.macro SSE2_2 name, target
    .globl \name
    .type \name, @function
\name:
    pushl %ebp
    movl %esp, %ebp
    pushl %eax
    pushl %ecx
    pushl %edx
    andl $-16, %esp
    subl $16, %esp
    movsd %xmm0, (%esp)
    movsd %xmm1, 8(%esp)
    call \target
    fstpl (%esp)
    movsd (%esp), %xmm0
    leal -12(%ebp), %esp
    popl %edx
    popl %ecx
    popl %eax
    popl %ebp
    ret
    .size \name, .-\name
.endm

    SSE2_1 ucrt_sse2_cos,   msvcrt_ci_cos
    SSE2_1 ucrt_sse2_sin,   msvcrt_ci_sin
    SSE2_1 ucrt_sse2_tan,   msvcrt_ci_tan
    SSE2_1 ucrt_sse2_acos,  msvcrt_ci_acos
    SSE2_1 ucrt_sse2_asin,  msvcrt_ci_asin
    SSE2_1 ucrt_sse2_atan,  msvcrt_ci_atan
    SSE2_1 ucrt_sse2_exp,   msvcrt_ci_exp
    SSE2_1 ucrt_sse2_log,   msvcrt_ci_log
    SSE2_1 ucrt_sse2_log10, ucrt_ci_log10
    SSE2_1 ucrt_sse2_sqrt,  msvcrt_ci_sqrt
    SSE2_2 ucrt_sse2_pow,   msvcrt_ci_pow

    .section .note.GNU-stack,"",@progbits
