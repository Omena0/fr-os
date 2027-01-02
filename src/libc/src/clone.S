/*
 * clone.S - calls after which the child cannot return as the parent does.
 */
#define SYS_EXIT    2
#define SYS_CLONE   8
#define EINVAL      22
#define VFORK_FLAGS 0x4111      /* CLONE_VFORK | CLONE_VM | SIGCHLD; clone.c checks these */

    .text

/*
 * int clone(int (*function)(void *), void *stack, int flags, void *argument,
 *           pid_t *parent_tid, void *tls, pid_t *child_tid)
 *
 * The child finds the function and its argument on its new stack.
 */
    .globl __clone
    .type __clone, @function
__clone:
    movq $-EINVAL, %rax
    testq %rdi, %rdi
    jz failed
    andq $-16, %rsi
    jz failed
    subq $16, %rsi
    movq %rdi, (%rsi)
    movq %rcx, 8(%rsi)
    movl %edx, %edi
    movq %r8, %rdx
    movq %r9, %r8
    movq 8(%rsp), %r10
    movl $SYS_CLONE, %eax
    syscall
    testq %rax, %rax
    js failed
    jz 1f
    ret
1:
    xorl %ebp, %ebp
    popq %rax
    popq %rdi
    call *%rax
    movl %eax, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2
    .size __clone, . - __clone

/*
 * pid_t vfork(void)
 *
 * The child has the stack of the parent, and overwrites the return address when it calls
 * something. So both keep it in a register, which the system call leaves alone.
 */
    .globl vfork
    .type vfork, @function
vfork:
    popq %rdx
    movl $VFORK_FLAGS, %edi
    xorl %esi, %esi
    movl $SYS_CLONE, %eax
    syscall
    pushq %rdx
    testq %rax, %rax
    js failed
    ret
    .size vfork, . - vfork

failed:
    movq %rax, %rdi
    jmp __clone_failed

    .section .note.GNU-stack, "", @progbits
