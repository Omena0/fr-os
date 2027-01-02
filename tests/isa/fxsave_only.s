/*
 * fxsave_only.s -- the four instructions that the kernel may use to save and load the registers of
 * programs, and others like them that it may not.
 */

    .text
    .globl exempt
exempt:
    fxsave64    (%rdi)
    fxrstor64    (%rdi)
    xsave64    (%rdi)
    xrstor64    (%rdi)

    /* --- everything below must be reported by the kernel profile --- */

    flds    (%rdi)
    fstps    (%rdi)
    fildl    (%rdi)
    fistpl    (%rdi)
    fldenv    (%rdi)
    fnstenv    (%rdi)
    fadds    (%rdi)
    fmul    %st(1)
    fchs
    fnstsw    %ax
    fxsave    (%rdi)
    fxrstor    (%rdi)
    xsaveopt64    (%rdi)
    ldmxcsr    (%rdi)
    stmxcsr    (%rdi)
    emms
    cvtsi2sd    %rax, %xmm0
    cvtsi2ss    %rax, %xmm0
    movaps    %xmm0, %xmm1
    ret
