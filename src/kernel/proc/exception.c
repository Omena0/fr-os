/*
 * exception.c - an exception in a program becomes a signal to it.
 */
#include <types.h>
#include <fpu.h>
#include <interrupt.h>
#include <klog.h>
#include <kprintf.h>
#include <signals.h>
#include <task.h>
#include <uapi/errno.h>
#include <uapi/ucontext.h>

KLOG_SUBSYSTEM("exception");

/* What went wrong in a calculation. The flags of the x87 and of SSE have the same order, and only
 * count if the program has not masked them. */
static int fpe_code(u64 vector)
{
    static const int codes[] = { FPE_FLTINV, FPE_FLTUND, FPE_FLTDIV,
                                 FPE_FLTOVF, FPE_FLTUND, FPE_FLTRES };
    const struct _libc_fpstate *state = current_task()->fpu_state;
    u32 flags;

    if (vector == VECTOR_DIVIDE_ERROR)
        return FPE_INTDIV;
    fpu_save(current_task()->fpu_state);
    flags = vector == VECTOR_FP_ERROR ? state->swd & ~state->cwd
                                      : state->mxcsr & ~(state->mxcsr >> 7);
    for (size_t i = 0; i < ARRAY_SIZE(codes); i++)
        if (flags & 1u << i)
            return codes[i];
    return SI_KERNEL;
}

/* `error` is why there is no page at the address, for a page fault. */
static struct siginfo_t describe(const struct interrupt_frame *f, u64 address, long error)
{
    struct siginfo_t info = { .si_signo = SIGSEGV, .si_code = SI_KERNEL };

    if (f->vector == VECTOR_PAGE_FAULT) {
        info.si_addr = (void *)(uintptr_t)address;
        info.si_code = error == -EACCES ? SEGV_ACCERR : SEGV_MAPERR;
        /* A mapping that is fine, of a file that has no such page or cannot be read. */
        if (error == -ENXIO || error == -EIO || error == -ENOSPC) {
            info.si_signo = SIGBUS;
            info.si_code = error == -ENXIO ? BUS_ADRERR : BUS_OBJERR;
        }
        return info;
    }
    switch (f->vector) {
    case VECTOR_DIVIDE_ERROR:
    case VECTOR_FP_ERROR:
    case VECTOR_SIMD_FP_ERROR:
        info.si_signo = SIGFPE;
        info.si_code = fpe_code(f->vector);
        break;
    case VECTOR_INVALID_OPCODE:
        info.si_signo = SIGILL;
        info.si_code = ILL_ILLOPN;
        break;
    case VECTOR_DEBUG:
        info.si_signo = SIGTRAP;
        info.si_code = TRAP_TRACE;
        break;
    case VECTOR_BREAKPOINT:
        info.si_signo = SIGTRAP;
        return info;
    case VECTOR_ALIGNMENT_CHECK:
        info.si_signo = SIGBUS;
        info.si_code = BUS_ADRALN;
        return info;
    default:
        return info;            /* the CPU does not tell which address */
    }
    info.si_addr = (void *)(uintptr_t)f->rip;
    return info;
}

void signal_exception(const struct interrupt_frame *f, u64 address, long error)
{
    struct siginfo_t info = describe(f, address, error);
    struct task *t = current_task();

    t->exception.vector = f->vector;
    t->exception.error_code = f->error_code;
    if (f->vector == VECTOR_PAGE_FAULT)
        t->exception.address = address;

    if (signal_ends_process(t, info.si_signo)) {
        char access[48] = "";

        if (f->vector == VECTOR_PAGE_FAULT)
            ksnprintf(access, sizeof(access), ", %s of %#lx",
                      f->error_code & PF_FETCH ? "execution" :
                      f->error_code & PF_WRITE ? "write" : "read", (unsigned long)address);
        klog(KLOG_WARN, "#EXC %s in %s (pid %u) at %#lx%s: signal %d",
             exception_name(f->vector), t->comm, t->pid, (unsigned long)f->rip, access,
             info.si_signo);
    }
    signal_send_info(t, &info);
}
