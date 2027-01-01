/*
 * setjmp.S - setjmp(3) and longjmp(3). The layout of the buffer is in setjmp.h.
 */
    .text
    .globl    setjmp
    .globl    _setjmp
    .globl    sigsetjmp
    .type    setjmp, @function
    .type    _setjmp, @function
    .type    sigsetjmp, @function
setjmp:
_setjmp:
    xorl    %esi, %esi
sigsetjmp:
    movq    %rbx, 0(%rdi)
    movq    %rbp, 8(%rdi)
    movq    %r12, 16(%rdi)
    movq    %r13, 24(%rdi)
    movq    %r14, 32(%rdi)
    movq    %r15, 40(%rdi)
    leaq    8(%rsp), %rdx           /* as it is after the return */
    movq    %rdx, 48(%rdi)
    movq    (%rsp), %rdx
    movq    %rdx, 56(%rdi)
    movslq    %esi, %rsi
    movq    %rsi, 64(%rdi)
    testl    %esi, %esi
    jnz    __setjmp_save_mask      /* returns 0 to the caller of this */
    xorl    %eax, %eax
    ret
    .size    sigsetjmp, .-sigsetjmp

    .globl    longjmp
    .globl    _longjmp
    .type    longjmp, @function
    .type    _longjmp, @function
longjmp:
_longjmp:
    movl    %esi, %eax
    testl    %eax, %eax
    jnz    1f
    incl    %eax
1:  movq    0(%rdi), %rbx
    movq    8(%rdi), %rbp
    movq    16(%rdi), %r12
    movq    24(%rdi), %r13
    movq    32(%rdi), %r14
    movq    40(%rdi), %r15
    movq    48(%rdi), %rsp
    jmp    *56(%rdi)
    .size    longjmp, .-longjmp

    .section .note.GNU-stack,"",@progbits
