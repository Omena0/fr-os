/*
 * cancel_point.S - a system call that a cancelled thread does not start.
 *
 * long __cancel_point(volatile uint32_t *cancelled, long number, long a, ..., long f)
 *
 * Between the look at `cancelled` and the system call, the signal of pthread_cancel() would
 * come too early to interrupt it and too late to be seen. So its handler knows these
 * addresses: in a thread that is between __cancel_point_begin and __cancel_point_end, the
 * system call has not done anything yet, and the handler continues at __cancel_point_cancel.
 * A system call that the signal interrupted and that starts again is there too.
 */
#define THREAD_CANCELLED 4096
#define SYS_EXIT   2
#define SYS_MUNMAP 33      /* create.c checks these */

    .text
    .globl __cancel_point, __cancel_point_begin, __cancel_point_end, __cancel_point_cancel
    .type __cancel_point, @function
__cancel_point:
    movq %rdi, %r11
    movq %rsi, %rax
    movq %rdx, %rdi
    movq %rcx, %rsi
    movq %r8, %rdx
    movq %r9, %r10
    movq 8(%rsp), %r8
    movq 16(%rsp), %r9
__cancel_point_begin:
    cmpl $0, (%r11)
    jne __cancel_point_cancel
    syscall
__cancel_point_end:
    ret
__cancel_point_cancel:
    movq $-THREAD_CANCELLED, %rax
    ret
    .size __cancel_point, . - __cancel_point

/*
 * void __unmap_and_exit(void *memory, size_t size)
 *
 * The end of a detached thread, whose stack is in that memory.
 */
    .globl __unmap_and_exit
    .type __unmap_and_exit, @function
__unmap_and_exit:
    movl $SYS_MUNMAP, %eax
    syscall
    xorl %edi, %edi
    movl $SYS_EXIT, %eax
    syscall
    ud2
    .size __unmap_and_exit, . - __unmap_and_exit

    .section .note.GNU-stack, "", @progbits
