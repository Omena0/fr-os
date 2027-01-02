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
 * There is no scratch register. Anything this code needs before the frame
 * exists has to come out of memory.
 *
 * Two facts make that possible without ever touching a register:
 *
 *   1. TSS.RSP0 holds the incoming task's kernel stack top, and the scheduler
 *      writes it with the same value it writes to
 *      syscall_cpus[cpu].kstack_top (sched.c, both unconditional). Reading it
 *      is `movq kernel_tss+4(%rip), %rsp` — RIP-relative, so it needs no
 *      register. It has to be reached this way rather than through
 *      syscall_cpus[cpu]: computing that address needs RDMSR, and RDMSR
 *      destroys EAX, EDX and ECX, which are RAX (the syscall number), RDX
 *      (the third argument) and RCX (the user RIP).
 *   2. RCX and R11 are dead one instruction after they are first pushed — both
 *      values are already on the stack by then — so R11 becomes the one
 *      scratch register this code ever needs.
 *
 * ---------------------------------------------------------------- GS
 * There is deliberately no SWAPGS here.
 *
 * this_cpu() reads GS.base with RDMSR on IA32_GS_BASE, which is the *hidden*
 * base. That is correct for as long as nothing exchanges the hidden base with
 * IA32_KERNEL_GS_BASE, and SWAPGS is exactly the instruction that does. The
 * invariant a SWAPGS-based entry relies on — that both MSRs hold the same
 * value, so the swap exchanges a value with itself — is not established
 * anywhere in this tree: kmain.S's vendor check writes 0xC0000102 only after
 * a comparison that can never succeed, so IA32_KERNEL_GS_BASE is still zero.
 * A SWAPGS here would therefore leave ring-0 code with a visible GS base of
 * zero for the duration of the syscall.
 *
 * Reading the hidden base directly is also what makes the entry immune to
 * ring 3: %gs-relative addressing uses the *visible* base, which CPL 3 can
 * set (CR4.FSGSBASE is set by the loader), so anything reached through a GS
 * memory operand in ring 0 is attacker-influenceable. IA32_GS_BASE has no such
 * problem, because only the kernel writes it.
 *
 * The matching return path is ret_to_user (interrupt_entry.S), which also does
 * not SWAPGS. The two must agree: if the iretq path ever starts swapping, this
 * file has to start swapping in the same place, and only once IA32_GS_BASE and
 * IA32_KERNEL_GS_BASE are known to hold the same value.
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
 * The pushes therefore run backwards through the field list. RCX and R11 each
 * appear twice: once in the register frame for the C code to read, and once at
 * the top for SYSRET, which takes RIP from RCX and RFLAGS from R11. SYSRET
 * does not load RSP at all in 64-bit mode, so the user RSP is restored
 * explicitly at the end.
 */

#include <gdt.h>

/* Must match SYSCALL_CPU_SIZE and the field offsets in syscall.h. */
#define SYSCALL_CPU_SIZE  64
#define SC_KSTACK_TOP     0
#define SC_RET_TO_USER    16

/* IA32_GS_BASE. The hidden GS base; there is no RDGSBASE on Intel. */
#define MSR_GS_BASE       0xC0000101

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

/* TSS.RSP0. Architected offset 4; the CPU reads it as a full 64 bits in long
 * mode, and gdt.c asserts the offset so the two cannot drift. */
#define TSS_RSP0_OFF      4

    .text

    .globl    syscall_entry
    .type    syscall_entry, @function
syscall_entry:
    /*
     * Nothing below may modify a general-purpose register until the callee-
     * saved six are on the stack. Both instructions are RIP-relative and
     * therefore clobber nothing.
     *
     * The parked user RSP and user RFLAGS are only needed later, and the
     * R11 that carried the RFLAGS in is about to be reused as scratch.
     * Nothing can observe the scratch in between: a syscall can only be
     * entered from CPL 3, and SFMASK cleared IF on entry, so neither an
     * interrupt nor a nested syscall can run here.
     */
    movq    %rsp, syscall_user_rsp_scratch(%rip)
    movq    %r11, syscall_user_rflags_scratch(%rip)
    movq    kernel_tss+TSS_RSP0_OFF(%rip), %rsp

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
     * R11's value has been in the frame since the third instruction above,
     * so it is the one register available for scratch from here on. RCX is
     * in the same position and is reused the same way.
     */
    movq    syscall_user_rsp_scratch(%rip), %r11

    /*
     * struct syscall_regs, pushed in reverse field order so that the
     * pushes below are the highest addresses and &regs is the lowest. Every
     * register pushed here still holds the value the syscall instruction
     * saw: the entry code has not written to RAX, RDI, RSI, RDX, R10, R8,
     * R9, RCX or R11 since the CPU loaded them.
     *
     * regs->r11 and regs->rflags are both the user's RFLAGS, and regs->rip
     * and regs->rcx are both the user's RIP: SYSCALL destroyed the user's
     * own RCX and R11, so those fields record what the instruction put
     * there rather than what the user had.
     *
     * R11 no longer holds the RFLAGS — it was reloaded with the user RSP
     * above and is the scratch register from here on — so both fields that
     * describe the RFLAGS are pushed from the parked copy instead. Pushing
     * R11 for `rflags` used to store the user RSP there, and a forked child
     * then resumed in user mode with the RSP as its RFLAGS.
     */
    pushq    %r11                        /* rsp    */
    pushq    syscall_user_rflags_scratch(%rip) /* rflags */
    pushq    %rcx                        /* rip    */
    pushq    syscall_user_rflags_scratch(%rip) /* r11    */
    pushq    %rcx                        /* rcx    */
    pushq    %r9
    pushq    %r8
    pushq    %r10
    pushq    %rdx
    pushq    %rsi
    pushq    %rdi
    pushq    %rax            /* lowest address == &regs */

    /*
     * This CPU's slot in syscall_cpus, resolved the same way this_cpu()
     * resolves the per-CPU area: RDMSR of the hidden GS base, whose offset
     * zero is percpu_data[cpu].cpu_id. Done here, before the call, so that
     * RDMSR -- which writes EAX and EDX -- cannot destroy the syscall's
     * return value. See the note on the return path.
     *
     * The MSR number goes in ECX, immediately before the RDMSR, and it has to
     * be written there at all: MSR_GS_BASE was defined at the top of this file
     * and never used, so the RDMSR read whatever ECX happened to contain.
     * SYSCALL loads the user's RIP into RCX and the entry code above reuses
     * RCX as scratch holding that same user RIP, so ECX here is a
     * *user-controlled value*. The first syscall of the boot happened to find
     * 0xC0000101 left in ECX by earlier boot code and read the right MSR; the
     * second read whatever the user had in RCX and got a different MSR's
     * contents. It came back as 0x000000008017a340 -- &percpu_data with the
     * top half missing -- and the dereference below faulted.
     */
    movl    $MSR_GS_BASE, %ecx
    rdmsr
    movq    %rax, %rbp        /* low 32 bits of GS.base */
    shlq    $32, %rdx        /* high 32 bits. WRMSR takes EDX:EAX, so
                       the halves are the other way round from
                       what a plain movq %rax, %rdx would
                       give — this is the mistake that made
                       two GS bases disagree all day. */
    orq    %rdx, %rbp        /* &percpu_data[cpu] */
    movl    (%rbp), %ebp        /* cpu_id; a 32-bit store zero-extends */
    shlq    $6, %rbp        /* cpu_id * sizeof(struct syscall_cpu) */
    leaq    syscall_cpus(%rip), %rdx    /* RDX is scratch: the user's RDX was
                       pushed into the frame long ago, and
                       RBP is about to become the final
                       address, so the offset needs somewhere
                       to live while it is added. */
    addq    %rbp, %rdx        /* &syscall_cpus[cpu_id] */
    movq    %rdx, %rbp        /* kept in a callee-saved register, which
                       the call below will hand back */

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
    /*
     * The only thing left to do on the return path is check whether this
     * frame may go back to user space at all. That check needs this CPU's
     * syscall_cpus slot, and *nothing* may touch RAX after the call, because
     * RAX is the syscall's return value and sysretq hands it to the user.
     *
     * RDMSR writes EAX and EDX, so it cannot be used here. The slot address
     * is therefore computed *before* the call, into RBP -- which is
     * callee-saved, so syscall_dispatch() gives it back untouched.
     *
     * This used to be done after the call, and the return value was simply
     * destroyed: `movq %rax, %rbp` overwrote it, and nothing ever put it back.
     * The comment claimed "RAX in particular is reloaded from the frame
     * afterwards, not before", and it was not. Every syscall returned the low
     * half of the GS base to user space. It went unnoticed because the
     * commonest syscall is write(), and libc mostly does not check its return.
     */
    cmpl    $0, SC_RET_TO_USER(%rbp)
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
     * SYSRETQ in 64-bit mode does not load RSP: the ring-3 stack pointer
     * is whatever RSP holds when the instruction retires. The user RSP
     * was parked in the register frame at the top of this path, so put it
     * back now — after every kernel access, and immediately before the
     * instruction that leaves.
     */
    movq    USER_RSP_DISP(%rsp), %rsp

    sti
    sysretq

    /* All registers but the callee-saved six are loaded. The frame for IRETQ
     * goes below struct syscall_regs; nothing of this stack is needed any more
     * once it is popped. */
#define IRET_BYTES        40
.Lreturn_all:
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
    iretq

.Lsyscall_lost:
    /* Rebuild a usable kernel stack for the panic handler. %rbp still holds
     * this CPU's syscall_cpus slot. */
    movq    SC_KSTACK_TOP(%rbp), %rsp
    call    syscall_lost_frame
1:    jmp    1b
    .size    syscall_entry, .-syscall_entry

    .section .note.GNU-stack,"",@progbits

/*
 * Scratch for the user RSP, which has to survive from the first instruction to
 * the eleventh. It is deliberately a private word in this file rather than
 * syscall_cpus[cpu].user_rsp: that field lives in the per-CPU array, whose
 * index is the very thing that cannot be computed until after the stack
 * switch.
 *
 * The RFLAGS has its own word for the same reason and a second one: R11
 * carries it in and is then immediately reused as scratch for the user RSP,
 * so the value has to be parked or it is gone by the time the frame is built.
 */
    .section .bss
    .align 8
    .local    syscall_user_rsp_scratch
    .type    syscall_user_rsp_scratch, @object
    .size    syscall_user_rsp_scratch, 8
syscall_user_rsp_scratch:
    .zero    8
    .align 8
    .local    syscall_user_rflags_scratch
    .type    syscall_user_rflags_scratch, @object
    .size    syscall_user_rflags_scratch, 8
syscall_user_rflags_scratch:
    .zero    8
    .section .text