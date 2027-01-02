/*
 * syscall_entry.S — ring 3 to ring 0 entry.
 *
 * At the SYSCALL instruction the CPU has put the user's RIP in RCX and the
 * user's RFLAGS in R11, loaded CS/SS from STAR, and cleared the RFLAGS bits
 * named in SFMASK. What it has *not* done is switch stacks: RSP is still the
 * user stack, and it is under the user's control.
 *
 * ---------------------------------------------------------------- register
 * pressure is the whole difficulty here. At a syscall boundary all sixteen
 * general-purpose registers hold live state:
 *
 *      rax rdi rsi rdx r10 r8 r9   user arguments (rax = syscall number)
 *      rcx r11                     the two SYSCALL clobbered (RIP, RFLAGS)
 *      rsp                         the user stack pointer
 *      rbx rbp r12 r13 r14 r15     callee-saved by the ABI, and preserved by
 *                                   libc's __syscallN callers, which are
 *                                   ordinary C functions as far as the
 *                                   compiler is concerned
 *
 * There is no scratch register. SWAPGS needs none, and gives the kernel its base of GS
 * (percpu.h), where this CPU has a place for the stack pointer of the program and knows the
 * kernel stack of the current task. Both are reached with one instruction that changes no
 * register.
 *
 * Frame layout on the kernel stack, from the bottom up (&regs is the
 * struct syscall_regs the C dispatcher is handed):
 *
 *     [rax][rdi][rsi][rdx][r10][r8][r9][rcx][r11][rip][rflags][rsp]
 *     [padding]
 *     [rbp][rbx][r12][r13][r14][r15]
 *     [user rip][user rflags]
 *     [padding]
 *
 * 176 bytes, a multiple of 16, so RSP is 16-byte aligned at the `call` as the
 * SysV ABI requires — provided the kernel stack top is 16-byte aligned, which
 * it is: it is a page-aligned vmalloc result plus a page-multiple size.
 *
 * The pushes therefore run backwards through the field list. RCX and R11 each appear twice in
 * the register frame, as the registers and as the RIP and RFLAGS that they stand for. SYSRET
 * takes RIP from RCX and RFLAGS from R11, and does not load RSP at all in 64-bit mode, so the
 * user RSP is restored explicitly at the end.
 */

#include <gdt.h>
#include <percpu_offsets.h>

/* sizeof(struct syscall_regs) plus the alignment padding above it, i.e. the
 * distance from &regs to the first register the return path pops. */
#define REG_FRAME_BYTES   104

/* Total frame size, &regs to the topmost padding slot. */
#define FRAME_BYTES       176

/* offsetof(struct syscall_regs, rsp) — where the user RSP is parked. */
#define REG_RSP_OFF       88

/*
 * Field offsets into struct syscall_regs, for the return path's restore.
 *
 * The frame is laid out by the pushes above, which run backwards through the
 * struct's field list, so field n sits at offset n * 8 from &regs. These are
 * spelled out rather than derived because the assembler cannot evaluate
 * offsetof(). RAX has no offset on purpose: it carries the return value and is
 * the one field the restore must not touch.
 */
#define REG_RDI_OFF       8
#define REG_RSI_OFF       16
#define REG_RDX_OFF       24
#define REG_R10_OFF       32
#define REG_R8_OFF        40
#define REG_R9_OFF        48
#define REG_RCX_OFF       56
#define REG_R11_OFF       64
#define REG_RIP_OFF       72
#define REG_RFLAGS_OFF    80

/* After REG_FRAME_BYTES and the eight pops, RSP sits one padding slot below
 * the top of the frame, so the user RSP is this far below it. */
#define USER_RSP_DISP  (-(FRAME_BYTES - 8 - REG_RSP_OFF))     /* -80 */

    .text

    .globl    syscall_entry
    .type    syscall_entry, @function
syscall_entry:
    /*
     * SFMASK cleared IF, so that nothing but an NMI can come before the stack is right.
     * interrupt_entry.S knows about that one.
     */
    swapgs
    movq    %rsp, %gs:PERCPU_USER_RSP
    movq    %gs:PERCPU_KSTACK_TOP, %rsp

    /* The return path's half of the frame, pushed from the top down. */
    pushq    $0            /* [padding] */
    pushq    %r11            /* user RFLAGS */
    pushq    %rcx            /* user RIP */
    pushq    %rbp
    pushq    %rbx
    pushq    %r12
    pushq    %r13
    pushq    %r14
    pushq    %r15
    pushq    $0            /* padding */

    /*
     * struct syscall_regs, in reverse field order, so that &regs is the lowest address. Every
     * register still holds what it had at the SYSCALL instruction, which has put RIP in RCX
     * and RFLAGS in R11, and lost what the program had there.
     */
    pushq    %gs:PERCPU_USER_RSP    /* rsp    */
    pushq    %r11            /* rflags */
    pushq    %rcx            /* rip    */
    pushq    %r11
    pushq    %rcx
    pushq    %r9
    pushq    %r8
    pushq    %r10
    pushq    %rdx
    pushq    %rsi
    pushq    %rdi
    pushq    %rax            /* lowest address == &regs */

    /* RSP is 16-byte aligned here, as the ABI requires at a call site. */
    /* Everything that still needs the kernel — asking whether this frame may
     * be returned to at all — happens while RSP is still the kernel stack.
     * Adopting the user RSP is the last thing done, immediately before
     * SYSRETQ, so no ring-0 instruction ever executes on memory the process
     * owns.
     *
     * &syscall_regs is at (%rsp); the return value is its first field.
     */
    movq    %rsp, %rdi
    call    syscall_dispatch
    /* From here on RAX is the result, and has to stay. */
    cmpq    $0, %gs:PERCPU_RET_TO_USER
    je    .Lsyscall_lost

    /*
     * Unlike the interrupt iretq path, this SYSRETQ path does not pass
     * through ret_to_user(). FS_BASE is a per-CPU register but the value
     * belongs to the task. A blocking syscall may context-switch to another
     * thread while its syscall frame is suspended; restore the resumed
     * task's thread pointer before returning to ring 3.
     *
     * syscall_dispatch() has placed the final result in RAX. The RAX slot
     * at (%rsp) is no longer needed for the syscall number, so use it to
     * preserve that result across the C helper call, then restore it.
     */
    movq    %rax, 0(%rsp)
    call    task_load_fs_current
    movq    0(%rsp), %rax

    /*
     * The register frame is restored in full, not just the half SYSRET needs.
     *
     * The SysV syscall ABI — the one glibc's inline asm and every hand-written
     * wrapper in this tree document — clobbers exactly RCX and R11 and nothing
     * else, because the kernel puts every other register back. Restoring only
     * the callee-saved six and the SYSRET pair leaves RDI, RSI, RDX, R10, R8
     * and R9 holding whatever the handler happened to leave in them, which is
     * kernel state: a caller that keeps a live value in an argument register
     * across a syscall reads a kernel address back out of it.
     *
     * That is not hypothetical. test_fork_basic() holds the fork'd pid in RDI
     * across wait4(), compares it on return, and got 0xffff8000bdca9428 — a
     * pointer into the task arena — instead of 4. The comparison failed and
     * read as "wait4 returned the wrong pid" when wait4 had returned correctly
     * and the *other* operand was the corrupt one.
     *
     * RAX is skipped on purpose: it carries the return value.
     *
     * The anchor is &regs itself, which is still at RSP on entry to this
     * block — the push sequence ended with RAX at the lowest address, so the
     * struct pointer is simply RSP. Stepping RSP forward by the whole frame
     * first would put every offset below past the struct's end and into the
     * padding and callee-saved slots above it.
     */
    movq    REG_RDI_OFF(%rsp), %rdi
    movq    REG_RSI_OFF(%rsp), %rsi
    movq    REG_RDX_OFF(%rsp), %rdx
    movq    REG_R10_OFF(%rsp), %r10
    movq    REG_R8_OFF(%rsp), %r8
    movq    REG_R9_OFF(%rsp), %r9

    /* SYSRETQ leaves RIP in RCX and RFLAGS in R11. That is what a caller of
     * the system call expects, but rt_sigreturn also goes back to code that an
     * interrupt had stopped anywhere, and it has to find its own values. */
    movq    REG_RCX_OFF(%rsp), %rcx
    movq    REG_R11_OFF(%rsp), %r11
    cmpq    REG_RIP_OFF(%rsp), %rcx
    jne    .Lreturn_all
    cmpq    REG_RFLAGS_OFF(%rsp), %r11
    jne    .Lreturn_all

    cli
    /* Ring 3 cannot disable IF; every user return must remain interruptible. */
    orq    $0x200, %r11

    addq    $REG_FRAME_BYTES, %rsp

    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbx
    popq    %rbp
    /*
     * The stack copies of the user RIP and RFLAGS are skipped, not popped:
     * SYSRETQ takes its RIP from RCX and RFLAGS from R11, and those come from
     * the register struct, which a signal delivery may have redirected.
     */
    addq    $16, %rsp

    /*
     * SYSRETQ does not load RSP, so the kernel is on the stack of the program for two
     * instructions. Interrupts have to be off: RFLAGS, and IF with it, come back from R11.
     */
    movq    USER_RSP_DISP(%rsp), %rsp
    swapgs
    sysretq

    /* All registers but the callee-saved six are loaded. The frame for IRETQ
     * goes below struct syscall_regs; nothing of this stack is needed any more
     * once it is popped. */
#define IRET_BYTES        40
.Lreturn_all:
    cli
    pushq    $USER_DATA_SELECTOR            /* SS */
    pushq    (REG_RSP_OFF + 8)(%rsp)
    pushq    (REG_RFLAGS_OFF + 16)(%rsp)
    orq    $0x200, (%rsp)                /* as above */
    pushq    $USER_CODE64_SELECTOR            /* CS */
    pushq    (REG_RIP_OFF + 32)(%rsp)
    movq    (IRET_BYTES + REG_FRAME_BYTES + 0)(%rsp), %r15
    movq    (IRET_BYTES + REG_FRAME_BYTES + 8)(%rsp), %r14
    movq    (IRET_BYTES + REG_FRAME_BYTES + 16)(%rsp), %r13
    movq    (IRET_BYTES + REG_FRAME_BYTES + 24)(%rsp), %r12
    movq    (IRET_BYTES + REG_FRAME_BYTES + 32)(%rsp), %rbx
    movq    (IRET_BYTES + REG_FRAME_BYTES + 40)(%rsp), %rbp
    swapgs
    iretq

.Lsyscall_lost:
    /* A usable kernel stack for the panic. */
    movq    %gs:PERCPU_KSTACK_TOP, %rsp
    call    syscall_lost_frame
1:    jmp    1b
    .size    syscall_entry, .-syscall_entry

    .section .note.GNU-stack,"",@progbits
