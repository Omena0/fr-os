/*
 * signal_frame.c - into a handler for a signal and back: what is on the stack of the program
 * meanwhile, and the alternate stack for it.
 */
#include <types.h>
#include <gdt.h>
#include <mm.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <task.h>
#include <uapi/errno.h>
#include "signal_frame.h"

/* A function that calls no others can have data in the 128 bytes below its stack pointer. */
#define RED_ZONE 128

/* The flags that a program may choose: CF PF AF ZF SF TF DF OF. Interrupts are always on. */
#define RFLAGS_USER_MASK 0xDD5ULL
#define RFLAGS_FIXED     0x202ULL

/* The handler is entered as if the restorer had called it. */
struct sig_frame {
    u64 padding;
    u64 restorer;               /* where the stack pointer of the handler starts */
    ucontext_t context;         /* and where it is for rt_sigreturn */
    struct siginfo_t info;
    struct _libc_fpstate fpu __attribute__((aligned(16)));
};

_Static_assert(sizeof(struct _libc_fpstate) == FPU_STATE_BYTES, "what FXSAVE writes");
_Static_assert(offsetof(struct sig_frame, restorer) % 16 == 8, "the alignment of a call");

static bool on_alternate_stack(const struct task *t, u64 rsp)
{
    return t->ss_size && rsp > t->ss_sp && rsp - t->ss_sp <= t->ss_size;
}

static stack_t alternate_stack(const struct task *t, u64 rsp)
{
    return (stack_t){
        .ss_sp = (void *)(uintptr_t)t->ss_sp,
        .ss_size = t->ss_size,
        .ss_flags = !t->ss_size ? SS_DISABLE : on_alternate_stack(t, rsp) ? SS_ONSTACK : 0,
    };
}

bool signal_frame_push(const struct task *t, int sig, const struct kernel_sigaction *ka,
                       const struct siginfo_t *info, u64 mask, struct sig_regs *r)
{
    struct sig_frame frame = { .restorer = ka->sa_restorer, .info = *info };
    greg_t *regs = frame.context.uc_mcontext.gregs;
    u64 rsp = *r->at[REG_RSP], top = rsp - RED_ZONE, at;
    bool alternate = on_alternate_stack(t, rsp);

    if (!(ka->sa_flags & SA_RESTORER) || !ka->sa_restorer)
        return false;
    if ((ka->sa_flags & SA_ONSTACK) && t->ss_size && !alternate) {
        top = t->ss_sp + t->ss_size;
        alternate = true;
    }
    if (top < sizeof(frame))
        return false;
    at = (top - sizeof(frame)) & ~0xFULL;
    if (alternate && at < t->ss_sp)
        return false;

    for (int i = 0; i <= REG_EFL; i++)
        regs[i] = (greg_t)*r->at[i];
    regs[REG_CSGSFS] = (greg_t)(USER_CODE64_SELECTOR | (u64)USER_DATA_SELECTOR << 48);
    regs[REG_TRAPNO] = (greg_t)t->exception.vector;
    regs[REG_ERR] = (greg_t)t->exception.error_code;
    regs[REG_CR2] = (greg_t)t->exception.address;
    regs[REG_OLDMASK] = (greg_t)mask;
    frame.context.uc_sigmask = mask;
    frame.context.uc_stack = alternate_stack(t, rsp);
    frame.context.uc_mcontext.fpregs = (void *)(uintptr_t)(at + offsetof(struct sig_frame, fpu));
    /* The kernel does not use these, so they are still those of the program. */
    fpu_save(&frame.fpu);
    if (copy_to_user(at, &frame, sizeof(frame)) < 0)
        return false;

    *r->at[REG_RSP] = at + offsetof(struct sig_frame, restorer);
    *r->at[REG_RIP] = ka->sa_handler;
    *r->at[REG_RCX] = ka->sa_handler;           /* as SYSRET leaves it */
    *r->at[REG_RDI] = (u64)sig;
    *r->at[REG_RSI] = at + offsetof(struct sig_frame, info);
    *r->at[REG_RDX] = at + offsetof(struct sig_frame, context);
    *r->at[REG_EFL] &= ~(RFLAGS_DF | RFLAGS_TF);
    *r->at[REG_R11] = *r->at[REG_EFL];
    fpu_reset();
    return true;
}

long sys_rt_sigreturn(struct syscall_regs *regs)
{
    struct sig_regs r = { .at = SIG_REGS_OF(regs) };
    struct _libc_fpstate fpu __attribute__((aligned(16)));
    const greg_t *from;
    ucontext_t context;

    if (copy_from_user(&context, regs->rsp, sizeof(context)) < 0)
        process_exit_group(0, SIGSEGV);
    from = context.uc_mcontext.gregs;
    /* IRETQ to an address that cannot be one would fail in the kernel. */
    if ((u64)from[REG_RIP] >= USER_ADDRESS_MAX || (u64)from[REG_RSP] >= USER_ADDRESS_MAX)
        process_exit_group(0, SIGSEGV);

    if (!context.uc_mcontext.fpregs) {
        fpu_reset();
    } else {
        if (copy_from_user(&fpu, (u64)(uintptr_t)context.uc_mcontext.fpregs, sizeof(fpu)) < 0)
            process_exit_group(0, SIGSEGV);
        fpu_restore_user(&fpu);
    }
    for (int i = 0; i <= REG_RIP; i++)
        *r.at[i] = (u64)from[i];
    regs->rflags = ((u64)from[REG_EFL] & RFLAGS_USER_MASK) | RFLAGS_FIXED;
    current_task()->sig_mask = context.uc_sigmask & ~SIG_UNBLOCKABLE;
    return (long)regs->rax;     /* which the caller takes for the result */
}

long sys_sigaltstack(u64 user_new, u64 user_old, u64 rsp)
{
    struct task *t = current_task();
    stack_t old = alternate_stack(t, rsp), new;

    if (user_new && copy_from_user(&new, user_new, sizeof(new)) < 0)
        return -EFAULT;
    if (user_old && copy_to_user(user_old, &old, sizeof(old)) < 0)
        return -EFAULT;
    if (!user_new)
        return 0;
    /* Not the one that is in use. */
    if (old.ss_flags & SS_ONSTACK)
        return -EPERM;
    if (new.ss_flags == SS_DISABLE) {
        t->ss_sp = 0;
        t->ss_size = 0;
        return 0;
    }
    if (new.ss_flags || !new.ss_sp || (u64)(uintptr_t)new.ss_sp > USER_ADDRESS_MAX ||
        new.ss_size > USER_ADDRESS_MAX - (u64)(uintptr_t)new.ss_sp)
        return -EINVAL;
    if (new.ss_size < MINSIGSTKSZ)
        return -ENOMEM;
    t->ss_sp = (u64)(uintptr_t)new.ss_sp;
    t->ss_size = new.ss_size;
    return 0;
}
