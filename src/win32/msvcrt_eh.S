// MSVC x86 C++ exception-handling entry points and helpers.
// The compiler-generated EH thunk loads the FuncInfo pointer into EAX and
// tail-jumps to __CxxFrameHandler3, so the wrappers preserve it as an extra
// argument for the C++ implementation.

	.text
	.globl __CxxFrameHandler
	.globl __CxxFrameHandler2
	.globl __CxxFrameHandler3
	.type __CxxFrameHandler3, @function
__CxxFrameHandler:
__CxxFrameHandler2:
__CxxFrameHandler3:
	pushl %ebp
	movl %esp, %ebp
	andl $-16, %esp
	subl $8, %esp        /* 8 + 24 (6 pushes) = 32 -> 16-byte aligned at call */
	pushl $0             /* nested_frame */
	pushl %eax           /* FuncInfo */
	pushl 20(%ebp)       /* dispatch */
	pushl 16(%ebp)       /* context */
	pushl 12(%ebp)       /* frame */
	pushl 8(%ebp)        /* exception record */
	call msvcrt_cxx_frame_handler
	movl %ebp, %esp
	popl %ebp
	ret
	.size __CxxFrameHandler3, .-__CxxFrameHandler3

	.globl msvcrt_eh_call_handler
	.type msvcrt_eh_call_handler, @function
msvcrt_eh_call_handler:
	pushl %ebp
	pushl %ebx
	pushl %esi
	pushl %edi
	movl 24(%esp), %ebp
	call *20(%esp)
	popl %edi
	popl %esi
	popl %ebx
	popl %ebp
	ret
	.size msvcrt_eh_call_handler, .-msvcrt_eh_call_handler


	.globl msvcrt_eh_call_filter
	.type msvcrt_eh_call_filter, @function
msvcrt_eh_call_filter:
	pushl %ebp
	pushl %ebx
	pushl %esi
	pushl %edi
	movl 20(%esp), %eax  /* filter */
	pushl 24(%esp)       /* arg */
	movl 32(%esp), %ebp  /* ebp */
	call *%eax
	addl $4, %esp
	popl %edi
	popl %esi
	popl %ebx
	popl %ebp
	ret
	.size msvcrt_eh_call_filter, .-msvcrt_eh_call_filter

	.globl msvcrt_eh_call_finally
	.type msvcrt_eh_call_finally, @function
msvcrt_eh_call_finally:
	movl 8(%esp), %ebp
	jmp *4(%esp)
	.size msvcrt_eh_call_finally, .-msvcrt_eh_call_finally

	.globl msvcrt_eh_continue_after_catch
	.type msvcrt_eh_continue_after_catch, @function
msvcrt_eh_continue_after_catch:
	movl 4(%esp), %edx
	movl 8(%esp), %eax
	movl -4(%edx), %esp
	leal 12(%edx), %ebp
	jmp *%eax
	.size msvcrt_eh_continue_after_catch, .-msvcrt_eh_continue_after_catch

	.globl msvcrt_setjmp3_asm
	.type msvcrt_setjmp3_asm, @function
msvcrt_setjmp3_asm:
	movl 4(%esp), %ecx
	movl %ebp, 0(%ecx)
	movl %ebx, 4(%ecx)
	movl %edi, 8(%ecx)
	movl %esi, 12(%ecx)
	movl %esp, 16(%ecx)
	movl (%esp), %eax
	movl %eax, 20(%ecx)
	leal 12(%esp), %eax
	pushl %eax
	pushl 12(%esp)
	pushl %ecx
	call msvcrt_setjmp3_init
	addl $12, %esp
	ret
	.size msvcrt_setjmp3_asm, .-msvcrt_setjmp3_asm

	.globl msvcrt_longjmp_asm
	.type msvcrt_longjmp_asm, @function
msvcrt_longjmp_asm:
	pushl 4(%esp)
	call msvcrt_longjmp_unwind
	addl $4, %esp
	movl 4(%esp), %ecx
	movl 8(%esp), %eax
	testl %eax, %eax
	jnz 1f
	incl %eax
1:
	movl 0(%ecx), %ebp
	movl 4(%ecx), %ebx
	movl 8(%ecx), %edi
	movl 12(%ecx), %esi
	movl 16(%ecx), %esp
	addl $4, %esp
	jmp *20(%ecx)
	.size msvcrt_longjmp_asm, .-msvcrt_longjmp_asm

	.section .note.GNU-stack,"",@progbits
