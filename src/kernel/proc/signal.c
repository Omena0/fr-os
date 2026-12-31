/*
 * signal.c - signal dispositions, the blocked mask and the pending set.
 *
 * A disposition is SIGACT_DFL, SIGACT_IGN, or the address of a user handler.
 * The kernel only stores them here; running a handler or taking the default
 * action happens when the task returns to user mode.
 */
#include <types.h>
#include <klog.h>
#include <kstring.h>
#include <task.h>
#include <sched.h>
#include <process.h>
#include <interrupt.h>
#include <signals.h>
#include <syscall.h>
#include <uapi/errno.h>
#include <uapi/signal.h>

/* The user half of the address space ends here; a handler address at or
 * above it could never be entered from ring 3. */
#define USER_ADDR_LIMIT 0x0000800000000000ULL

/* Signals raised by the instruction that was running. They cannot be left
 * pending while blocked: the instruction would simply fault again. */
#define SIG_FAULT_MASK (SIG_BIT(SIGSEGV) | SIG_BIT(SIGBUS) | SIG_BIT(SIGFPE) | \
                        SIG_BIT(SIGILL) | SIG_BIT(SIGTRAP))

/* Below the user stack pointer, a leaf function may keep data in the 128 bytes
 * the SysV ABI calls the red zone; the handler frame has to go below that. */
#define SIG_RED_ZONE    128

/* The frame a handler finds on the user stack, at the address rt_sigreturn is
 * entered with. Field order is fixed: it is read back by sys_rt_sigreturn(). */
struct sig_saved {
    u64 rax, rdi, rsi, rdx, r10, r8, r9, rcx, r11, rip, rflags, rsp, blocked;
};
#define SIG_FRAME_BYTES 112     /* >= sizeof(struct sig_saved), 16-aligned */

/* SA_SIGINFO stages a struct siginfo_t and an unsigned context below the saved
 * frame in the same stack region. Both are 16-aligned and fixed-size. */
#define SIG_INFO_BYTES 32       /* == sizeof(struct siginfo_t), rounded up */
#define SIG_UC_BYTES   128      /* opaque ucontext placeholder, 16-aligned */

/* The RFLAGS bits a user program may choose: CF PF AF ZF SF TF DF OF. IF is
 * forced on, and IOPL, NT, AC, ID and the rest stay as the kernel set them. */
#define RFLAGS_USER_MASK 0xDD5ULL
#define RFLAGS_FIXED     0x202ULL
#define RFLAGS_DF        0x400ULL

/* The registers a signal frame preserves, as pointers into whichever frame the
 * return path owns: struct syscall_regs or struct interrupt_frame. Both have all
 * twelve. */
struct sig_regs {
    u64 *rax, *rdi, *rsi, *rdx, *r10, *r8, *r9, *rcx, *r11, *rip, *rflags, *rsp;
    bool restart;       /* the call returned -ERESTARTSYS */
    u64 number;         /* and this is its system call number */
};

/* Length of the SYSCALL instruction that RIP points after. */
#define SYSCALL_INSN_BYTES 2

/* Make the interrupted system call run again when user mode resumes. */
static void sig_restart_call(struct sig_regs *r)
{
    *r->rax = r->number;
    *r->rip -= SYSCALL_INSN_BYTES;
    r->restart = false;
}

static bool sig_in_range(int sig)
{
    return sig >= 1 && sig < NSIG;
}

static bool sig_is_fault(int sig)
{
    return (SIG_BIT(sig) & SIG_FAULT_MASK) != 0;
}

/* Default action is ignore for these. SIGCHLD, SIGURG and SIGWINCH are the
 * classic ignore-by-default signals. The stop and continue signals are *not* in
 * this list: SIGCONT's default resumes a stopped task, and the stop signals'
 * default stops the task (handled separately in signal_deliver). */
static bool sig_default_ignored(int sig)
{
    switch (sig) {
    case SIGCHLD:
    case SIGURG:
    case SIGWINCH:
        return true;
    default:
        return false;
    }
}

/* Default action is to stop the task (job control). SIGSTOP is uncatchable;
 * the others can be caught, in which case they run a handler instead. */
static bool sig_stops_default(int sig)
{
    switch (sig) {
    case SIGSTOP:
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU:
        return true;
    default:
        return false;
    }
}

static int sig_next(const struct task *t)
{
    u64 pending = __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST);
    u64 deliverable = pending & (~t->sig_mask | SIG_FAULT_MASK);

    if (!deliverable)
        return 0;
    return __builtin_ctzll(deliverable) + 1;
}

/* True when `sig` has at least one queued entry in the FIFO. */
static bool sigrt_pending(const struct task *t, int sig)
{
    u16 i;

    for (i = 0; i < t->sigrt_count; i++) {
        u16 idx = (u16)((t->sigrt_head + i) % SIGRT_QUEUE_MAX);
        if (t->sigrt_queue[idx].sig == sig)
            return true;
    }
    return false;
}

/* Push one queued real-time signal. Returns 0 or -EAGAIN when full. */
static int sigrt_push(struct task *t, int sig, const struct siginfo_t *info)
{
    if (t->sigrt_count >= SIGRT_QUEUE_MAX)
        return -EAGAIN;
    t->sigrt_queue[t->sigrt_tail].sig = sig;
    t->sigrt_queue[t->sigrt_tail].info = *info;
    t->sigrt_tail = (u16)((t->sigrt_tail + 1) % SIGRT_QUEUE_MAX);
    t->sigrt_count++;
    __atomic_fetch_or(&t->sig_pending, SIG_BIT(sig), __ATOMIC_SEQ_CST);
    return 0;
}

/* Pop the oldest queued entry for `sig` into `out`. Returns 0 or -ENOENT.
 * Does not touch sig_pending: the caller (signal_deliver) clears the bit and
 * re-sets it when more entries for the same signal remain. */
static int sigrt_pop(struct task *t, int sig, struct siginfo_t *out)
{
    u16 i;

    for (i = 0; i < t->sigrt_count; i++) {
        u16 idx = (u16)((t->sigrt_head + i) % SIGRT_QUEUE_MAX);

        if (t->sigrt_queue[idx].sig != sig)
            continue;
        if (out)
            *out = t->sigrt_queue[idx].info;
        /* Compaction: shift the remaining entries down by one. */
        for (u16 j = i + 1; j < t->sigrt_count; j++) {
            u16 src = (u16)((t->sigrt_head + j) % SIGRT_QUEUE_MAX);
            u16 dst = (u16)((t->sigrt_head + j - 1) % SIGRT_QUEUE_MAX);
            t->sigrt_queue[dst] = t->sigrt_queue[src];
        }
        t->sigrt_count--;
        t->sigrt_tail = (u16)((t->sigrt_tail + SIGRT_QUEUE_MAX - 1) %
                              SIGRT_QUEUE_MAX);
        return 0;
    }
    return -ENOENT;
}

bool signal_has_unblocked_action(const struct task *t)
{
    u64 pending;
    u64 deliverable;

    if (!t)
        return false;
    pending = __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST);
    deliverable = pending & (~t->sig_mask | SIG_FAULT_MASK);
    while (deliverable) {
        int sig = __builtin_ctzll(deliverable) + 1;
        u64 bit = SIG_BIT(sig);
        u64 action = t->sig_actions[sig].sa_handler;

        deliverable &= ~bit;
        if (action == SIGACT_IGN && !sig_is_fault(sig))
            continue;
        if ((action == SIGACT_DFL || action == SIGACT_IGN) &&
            !sig_is_fault(sig) && sig_default_ignored(sig))
            continue;
        return true;
    }
    return false;
}

/* A fatal signal ends the whole process, whichever thread takes it. */
static __noreturn void sig_terminate(int sig)
{
    process_exit_group(0, sig);
}

/*
 * A stopped task cannot run delivery, so the signals that must act on it now
 * have to reach it: SIGCONT resumes it (and is then delivered for its handler,
 * or discarded by the default action), and SIGKILL wakes it so that delivery can
 * terminate it. A parent blocked in wait4 is woken to report the change.
 *
 * Returns false if this does not apply to `sig` or to the state `t` is in. The
 * caller holds task_all_lock, which keeps t->parent alive.
 */
static bool signal_resume_locked(struct task *t, int sig)
{
    struct task *parent = t->parent;

    if ((sig != SIGCONT && sig != SIGKILL) ||
        __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != TASK_STOPPED)
        return false;

    if (sig == SIGCONT) {
        /* Continue discards pending stop signals, as POSIX requires. */
        __atomic_fetch_and(&t->sig_pending,
                           ~(SIG_BIT(SIGSTOP) | SIG_BIT(SIGTSTP) |
                             SIG_BIT(SIGTTIN) | SIG_BIT(SIGTTOU)),
                           __ATOMIC_SEQ_CST);
        t->stop_signal = 0;
        t->continue_pending = true;
    }
    __atomic_fetch_or(&t->sig_pending, SIG_BIT(sig), __ATOMIC_SEQ_CST);
    sched_wake(t);
    if (parent && parent != t &&
        __atomic_load_n(&parent->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED)
        sched_wake(parent);
    return true;
}

/* Wake a task out of a blocking call if it has a signal to act on. The call
 * looks at its own condition again, so a wake that was not needed is harmless. */
static void signal_wake(struct task *t)
{
    if (!signal_has_unblocked_action(t))
        return;
    if (t->sleeping)
        sched_interrupt_sleep(t);
    else if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED)
        sched_wake(t);
}

/* Make `sig` pending on `t` and record who sent it. */
static void signal_queue(struct task *t, int sig, u32 sender_pid, u32 sender_uid)
{
    /* Delivery reads si_pid and si_uid from these slots, so they come before
     * the pending bit. */
    __atomic_store_n(&t->sig_sender_pid[sig], sender_pid, __ATOMIC_RELEASE);
    __atomic_store_n(&t->sig_sender_uid[sig], sender_uid, __ATOMIC_RELEASE);

    /* Real-time signals are queued so each send delivers once with the value
     * the sender carried. A standard signal coalesces to one pending bit. */
    if (sig >= SIGRTMIN && sig <= SIGRTMAX) {
        struct siginfo_t si;

        memset(&si, 0, sizeof(si));
        si.si_signo = sig;
        si.si_code = SI_USER;
        si.si_pid = (int)sender_pid;
        si.si_uid = (int)sender_uid;
        if (sigrt_push(t, sig, &si) == 0)
            return;
    }
    __atomic_fetch_or(&t->sig_pending, SIG_BIT(sig), __ATOMIC_SEQ_CST);
}

/* Send to a task while task_all_lock is held, as a walk over all tasks does. */
static void signal_send_locked(struct task *t, int sig, u32 sender_pid,
                               u32 sender_uid)
{
    signal_queue(t, sig, sender_pid, sender_uid);
    if (!signal_resume_locked(t, sig))
        signal_wake(t);
}

/* Send to a task the caller holds a reference to. Takes task_all_lock. */
void signal_send_from(struct task *t, int sig, u32 sender_pid, u32 sender_uid)
{
    if (!t || !sig_in_range(sig))
        return;

    signal_queue(t, sig, sender_pid, sender_uid);
    if (sig == SIGCONT || sig == SIGKILL) {
        u64 flags = spinlock_irqsave(&task_all_lock);
        bool resumed = signal_resume_locked(t, sig);

        spinlock_unlock_irqrestore(&task_all_lock, flags);
        if (resumed)
            return;
    }
    signal_wake(t);
}

void signal_send(struct task *t, int sig)
{
    struct task *sender = current_task();

    signal_send_from(t, sig,
                     sender ? (u32)sender->pid : 0,
                     sender ? (u32)sender->cred.uid : 0);
}

void process_deliver_signal(int signo, struct interrupt_frame *frame)
{
    (void)frame;
    signal_send(current_task(), signo);
}

static void sig_setup_frame(struct task *t, int sig, struct kernel_sigaction *ka,
                struct sig_regs *r, const struct siginfo_t *rt)
{
    struct sig_saved s;
    struct siginfo_t info;
    u64 handler = ka->sa_handler;
    u64 restorer = ka->sa_restorer;
    u64 base, top, frame, entry_sp, info_addr, uc_addr;
    bool on_alt = false;
    bool with_info = (ka->sa_flags & SA_SIGINFO) != 0;
    u64 extra = with_info ? (SIG_INFO_BYTES + SIG_UC_BYTES) : 0;

    if (!(ka->sa_flags & SA_RESTORER) || restorer == 0)
        sig_terminate(SIGSEGV);
    if (*r->rsp < SIG_RED_ZONE + SIG_FRAME_BYTES + 8 + extra)
        sig_terminate(SIGSEGV);

    /* SA_ONSTACK runs the handler on the task's alternate stack when it is
     * configured and the task is not already running a handler there. Once we
     * are on the alternate stack, *r->rsp already points into it, so a nested
     * delivery keeps growing down through it rather than re-entering the top. */
    base = *r->rsp;
    if ((ka->sa_flags & SA_ONSTACK) && t->ss_size && t->ss_sp &&
        !(t->ss_flags & SS_ONSTACK)) {
        base = t->ss_sp + t->ss_size;
        on_alt = true;
    }
    top = (base - SIG_RED_ZONE) & ~0xFULL;

    /* Frame layout, lowest address first: the return address slot the handler
     * is entered with, the saved context above it, and for SA_SIGINFO the
     * siginfo_t and ucontext above that. The handler's entry point is the
     * lowest byte of the block, so nothing the handler pushes can reach the
     * staged siginfo/ucontext, and - critically - the ucontext region can
     * never overlap the restorer slot at entry_sp. */
    if (with_info) {
        uc_addr = top - SIG_UC_BYTES;
        info_addr = uc_addr - SIG_INFO_BYTES;
        frame = info_addr - SIG_FRAME_BYTES;
    } else {
        frame = top - SIG_FRAME_BYTES;
    }
    entry_sp = frame - 8;
    if (on_alt) {
        u64 bottom = frame;

        if (bottom < t->ss_sp || entry_sp < t->ss_sp)
            sig_terminate(SIGSEGV);
        t->ss_flags |= SS_ONSTACK;
    }

    s.rax = *r->rax;
    s.rdi = *r->rdi;
    s.rsi = *r->rsi;
    s.rdx = *r->rdx;
    s.r10 = *r->r10;
    s.r8 = *r->r8;
    s.r9 = *r->r9;
    s.rcx = *r->rcx;
    s.r11 = *r->r11;
    s.rip = *r->rip;
    s.rflags = *r->rflags;
    s.rsp = *r->rsp;
    s.blocked = t->sig_mask;

    /* The handler is entered as if called: its return address (the restorer)
     * sits at entry_sp, and entry_sp + 8 is the saved context. */

    if (copy_to_user(frame, &s, sizeof(s)) < 0)
        sig_terminate(SIGSEGV);
    if (copy_to_user(entry_sp, &restorer, sizeof(restorer)) < 0)
        sig_terminate(SIGSEGV);

    if (with_info) {
        u8 zero_uc[SIG_UC_BYTES] = { 0 };

        memset(&info, 0, sizeof(info));
        info.si_signo = sig;
        info.si_errno = 0;
        if (rt) {
            info.si_code = rt->si_code;
            info.si_pid = rt->si_pid;
            info.si_uid = rt->si_uid;
            info.si_value = rt->si_value;
        } else {
            info.si_code = SI_USER;
            info.si_pid = (int)t->sig_sender_pid[sig];
            info.si_uid = (int)t->sig_sender_uid[sig];
        }
        if (copy_to_user(info_addr, &info, sizeof(info)) < 0 ||
            copy_to_user(uc_addr, zero_uc, sizeof(zero_uc)) < 0)
            sig_terminate(SIGSEGV);
    }

    t->sig_mask |= ka->sa_mask;
    if (!(ka->sa_flags & SA_NODEFER))
        t->sig_mask |= SIG_BIT(sig);
    t->sig_mask &= ~SIG_UNBLOCKABLE;

    if (ka->sa_flags & SA_RESETHAND)
        memset(ka, 0, sizeof(*ka));

    *r->rsp = entry_sp;
    *r->rip = handler;
    *r->rdi = (u64)sig;
    *r->rsi = with_info ? info_addr : 0;
    *r->rdx = with_info ? uc_addr : 0;
    *r->rcx = handler;
    *r->rflags &= ~RFLAGS_DF;
}

/*
 * Stop the current task (the default action of SIGSTOP, SIGTSTP, SIGTTIN and
 * SIGTTOU). Publish the stop state, wake a parent blocked in wait4 so it can
 * report WUNTRACED, then go off the CPU. This function returns only when a
 * SIGCONT (or SIGKILL) resumes the task; the caller then treats delivery as
 * complete for the stop signal.
 */
static void sig_stop_current(struct task *t, int sig)
{
    struct task *parent = NULL;
    int parent_state = -1;
    u64 flags;

    /*
     * Publish the stopped state and take the child off the run queue under
     * task_all_lock, exactly like task_exit_current() publishes a zombie.
     * Only then wake a parent blocked in wait4. If the parent is woken
     * first, it rescans while this task is still TASK_RUNNING, re-blocks,
     * and this later STOPPED publication never wakes it again — a lost
     * wakeup that leaves the child stopped-but-unreported forever.
     */
    flags = spinlock_irqsave(&task_all_lock);
    t->stop_signal = sig;
    t->stop_reported = false;
    __atomic_store_n(&t->state, TASK_STOPPED, __ATOMIC_RELEASE);
    sched_remove(t);
    if (t->parent && t->parent != t) {
        struct list_head *pos;

        list_for_each(pos, &task_all_list) {
            struct task *c = list_entry(pos, struct task, all_node);

            if (c == t->parent && !c->reaped) {
                parent = c;
                task_get(parent);
                parent_state = (int)parent->state;
                break;
            }
        }
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    if (parent && parent_state == TASK_BLOCKED)
        sched_wake_nopreempt(parent);
    if (parent)
        task_put(parent);

    schedule();
}

bool signal_interrupted(void)
{
    struct task *t = current_task();
    int sig;

    while (t && (sig = sig_next(t)) != 0) {
        u64 handler = t->sig_actions[sig].sa_handler;
        bool ignored = handler == SIGACT_IGN;

        if (sig_is_fault(sig) || (handler != SIGACT_DFL && !ignored))
            return true;
        if (!ignored && !sig_stops_default(sig) && !sig_default_ignored(sig) &&
            sig != SIGCONT)
            return true;

        /* Everything else is dealt with here, and the wait goes on. */
        __atomic_fetch_and(&t->sig_pending, ~SIG_BIT(sig), __ATOMIC_SEQ_CST);
        while (sigrt_pop(t, sig, NULL) == 0)
            ;
        if (!ignored && sig_stops_default(sig))
            sig_stop_current(t, sig);
    }
    return false;
}

bool signal_is_discarded(const struct task *t, int sig)
{
    return (t->sig_mask & SIG_BIT(sig)) ||
           t->sig_actions[sig].sa_handler == SIGACT_IGN;
}

static bool signal_deliver(struct sig_regs *r)
{
    struct task *t = current_task();
    int sig;

    if (!t)
        return false;
    for (;;) {
        struct kernel_sigaction *ka;
        struct siginfo_t rt_info;
        const struct siginfo_t *rt = NULL;

        sig = sig_next(t);
        if (!sig) {
            if (r->restart)
                sig_restart_call(r);
            return false;
        }
        __atomic_fetch_and(&t->sig_pending, ~SIG_BIT(sig), __ATOMIC_SEQ_CST);
        ka = &t->sig_actions[sig];

        /* A real-time signal delivers one queued entry at a time: pop the
         * oldest, and re-raise the pending bit while more remain. */
        if (sig >= SIGRTMIN && sig <= SIGRTMAX) {
            if (sigrt_pop(t, sig, &rt_info) == 0) {
                rt = &rt_info;
                if (sigrt_pending(t, sig)) {
                    __atomic_fetch_or(&t->sig_pending, SIG_BIT(sig),
                                      __ATOMIC_SEQ_CST);
                }
            }
        }

        /* SIGCONT's default on a running task is to discard it. A stopped
         * task is already resumed at send time (signal_send), so the bit here
         * is only ever a "nothing to do" for a running task, or a handler. */
        if (sig == SIGCONT &&
            (ka->sa_handler == SIGACT_DFL || ka->sa_handler == SIGACT_IGN))
            continue;

        if (ka->sa_handler == SIGACT_IGN && !sig_is_fault(sig))
            continue;
        if (ka->sa_handler == SIGACT_DFL || ka->sa_handler == SIGACT_IGN) {
            if (!sig_is_fault(sig) && sig_stops_default(sig)) {
                /* Returns when SIGCONT or SIGKILL has resumed the task. */
                sig_stop_current(t, sig);
                continue;
            }
            if (!sig_is_fault(sig) && sig_default_ignored(sig))
                continue;
            sig_terminate(sig);
        }
        if (r->restart) {
            if (ka->sa_flags & SA_RESTART)
                sig_restart_call(r);
            else
                *r->rax = (u64)-EINTR;
        }
        sig_setup_frame(t, sig, ka, r, rt);
        return true;
    }
}

void signal_deliver_syscall(struct syscall_regs *regs, u64 number)
{
    struct sig_regs r = {
        .rax = &regs->rax, .rdi = &regs->rdi, .rsi = &regs->rsi,
        .rdx = &regs->rdx, .r10 = &regs->r10, .r8 = &regs->r8,
        .r9 = &regs->r9, .rcx = &regs->rcx, .r11 = &regs->r11,
        .rip = &regs->rip, .rflags = &regs->rflags, .rsp = &regs->rsp,
        .restart = (s64)regs->rax == -ERESTARTSYS, .number = number,
    };

    signal_deliver(&r);
}

void signal_deliver_interrupt(struct interrupt_frame *frame)
{
    struct task *t = current_task();
    struct sig_resume *rec;
    struct sig_regs r = { 0 };

    if (!t || !sig_next(t))
        return;

    rec = &t->sig_resume;
    rec->rax = frame->rax;
    rec->rdi = frame->rdi;
    rec->rsi = frame->rsi;
    rec->rdx = frame->rdx;
    rec->rcx = frame->rcx;
    rec->r8 = frame->r8;
    rec->r9 = frame->r9;
    rec->r10 = frame->r10;
    rec->r11 = frame->r11;
    rec->rip = frame->rip;
    rec->rflags = frame->rflags;
    rec->rsp = frame->rsp;

    r.rax = &rec->rax;
    r.rdi = &rec->rdi;
    r.rsi = &rec->rsi;
    r.rdx = &rec->rdx;
    r.r10 = &rec->r10;
    r.r8 = &rec->r8;
    r.r9 = &rec->r9;
    r.rcx = &rec->rcx;
    r.r11 = &rec->r11;
    r.rip = &rec->rip;
    r.rflags = &rec->rflags;
    r.rsp = &rec->rsp;

    rec->valid = signal_deliver(&r);
}

void signal_apply_resume(struct interrupt_frame *frame)
{
    struct task *t = current_task();
    struct sig_resume *rec;

    if (!t || !t->sig_resume.valid)
        return;
    rec = &t->sig_resume;
    rec->valid = false;
    frame->rax = rec->rax;
    frame->rdi = rec->rdi;
    frame->rsi = rec->rsi;
    frame->rdx = rec->rdx;
    frame->rcx = rec->rcx;
    frame->r8 = rec->r8;
    frame->r9 = rec->r9;
    frame->r10 = rec->r10;
    frame->r11 = rec->r11;
    frame->rip = rec->rip;
    frame->rflags = rec->rflags;
    frame->rsp = rec->rsp;
}

long sys_rt_sigreturn(struct syscall_regs *regs)
{
    struct task *t = current_task();
    struct sig_saved s;

    if (!t)
        return -ESRCH;
    if (copy_from_user(&s, regs->rsp, sizeof(s)) < 0)
        sig_terminate(SIGSEGV);
    if (s.rip >= USER_ADDR_LIMIT || s.rsp >= USER_ADDR_LIMIT)
        sig_terminate(SIGSEGV);

    regs->rdi = s.rdi;
    regs->rsi = s.rsi;
    regs->rdx = s.rdx;
    regs->r10 = s.r10;
    regs->r8 = s.r8;
    regs->r9 = s.r9;
    regs->rip = s.rip;
    regs->rcx = s.rip;
    regs->rflags = (s.rflags & RFLAGS_USER_MASK) | RFLAGS_FIXED;
    regs->r11 = regs->rflags;
    regs->rsp = s.rsp;
    t->sig_mask = s.blocked & ~SIG_UNBLOCKABLE;
    /* Leaving a handler that ran on the alternate stack. */
    t->ss_flags &= ~SS_ONSTACK;
    return (long)s.rax;
}

long sys_sigaltstack(const struct sigaltstack *user_ss,
                     const struct sigaltstack *user_oss)
{
    struct task *t = current_task();
    struct sigaltstack nss;
    struct sigaltstack oss;

    if (!t)
        return -ESRCH;

    oss.ss_sp = (void *)(uintptr_t)t->ss_sp;
    oss.ss_size = (size_t)t->ss_size;
    oss.ss_flags = (int)(t->ss_flags & SS_ONSTACK);
    if (!t->ss_sp && !t->ss_size)
        oss.ss_flags |= SS_DISABLE;

    if (user_oss) {
        if (copy_to_user((u64)(uintptr_t)user_oss, &oss, sizeof(oss)) < 0)
            return -EFAULT;
    }

    if (!user_ss)
        return 0;

    if (copy_from_user(&nss, (u64)(uintptr_t)user_ss, sizeof(nss)) < 0)
        return -EFAULT;

    if (nss.ss_flags == SS_DISABLE) {
        /* Cannot disable or replace the stack we are currently running on. */
        if (t->ss_flags & SS_ONSTACK)
            return -EPERM;
        t->ss_sp = 0;
        t->ss_size = 0;
        t->ss_flags = 0;
        return 0;
    }
    if (nss.ss_flags != 0)
        return -EINVAL;
    if (t->ss_flags & SS_ONSTACK)
        return -EPERM;
    if (!nss.ss_sp || nss.ss_size < MINSIGSTKSZ)
        return -EINVAL;
    if ((uintptr_t)nss.ss_sp > USER_ADDR_LIMIT ||
        nss.ss_size > USER_ADDR_LIMIT - (uintptr_t)nss.ss_sp)
        return -EINVAL;

    t->ss_sp = (u64)(uintptr_t)nss.ss_sp;
    t->ss_size = nss.ss_size;
    t->ss_flags = 0;
    return 0;
}

static bool sig_may_send(const struct task *from, const struct task *to)
{
    return from->cred.uid == 0 || from->cred.uid == to->cred.uid;
}

/*
 * kill(2). pid > 0 names one process; pid == 0 the caller's process group;
 * pid < -1 the group -pid; pid == -1 every process except the caller and init.
 * Signal 0 checks that the target exists and may be signalled, and sends
 * nothing.
 */
long sys_kill(s64 pid, s64 sig)
{
    struct task *me = current_task();
    struct list_head *pos;
    u64 flags;
    long matched = 0;
    long err = -ESRCH;

    if (!me)
        return -ESRCH;
    if (sig < 0 || sig >= NSIG)
        return -EINVAL;

    if (pid > 0) {
        struct task *t = task_find_by_pid((u32)pid);

        if (!t)
            return -ESRCH;
        if (!sig_may_send(me, t)) {
            task_put(t);
            return -EPERM;
        }
        if (sig)
            signal_send(t, (int)sig);
        task_put(t);
        return 0;
    }

    flags = spinlock_irqsave(&task_all_lock);
    list_for_each(pos, &task_all_list) {
        struct task *t = list_entry(pos, struct task, all_node);
        bool hit;

        if (t->state == TASK_ZOMBIE || t->state == TASK_DEAD || t->reaped)
            continue;
        if (pid == -1)
            hit = t->pid != 1 && t != me;
        else
            hit = t->pgid == (pid == 0 ? me->pgid : (u32)-pid);
        if (!hit)
            continue;
        if (!sig_may_send(me, t)) {
            err = -EPERM;
            continue;
        }
        matched++;
        if (sig)
            signal_send_locked(t, (int)sig, me->pid, me->cred.uid);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    return matched ? 0 : err;
}

/* The terminal's way to send ^C, ^\ and ^Z. The kernel is the sender, so si_pid
 * and si_uid are 0. */
long signal_group(u32 pgid, int sig)
{
    struct list_head *pos;
    u64 flags;
    long matched = 0;

    if (sig && !sig_in_range(sig))
        return -EINVAL;

    flags = spinlock_irqsave(&task_all_lock);
    list_for_each(pos, &task_all_list) {
        struct task *t = list_entry(pos, struct task, all_node);

        if (t->state == TASK_ZOMBIE || t->state == TASK_DEAD || t->reaped ||
            t->pgid != pgid)
            continue;
        matched++;
        if (sig)
            signal_send_locked(t, sig, 0, 0);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return matched;
}

/* Send a signal to one thread. Signal zero performs the same existence and
 * permission check as kill(2) without queuing a signal. */
long sys_tkill(s64 tid, s64 sig)
{
    struct task *me = current_task();
    struct task *target;

    if (!me || tid <= 0 || (u64)tid > 0xffffffffULL)
        return -ESRCH;
    if (sig < 0 || sig >= NSIG)
        return -EINVAL;

    target = task_find_by_tid((u32)tid);
    if (!target)
        return -ESRCH;
    if (target->state == TASK_ZOMBIE || target->state == TASK_DEAD) {
        task_put(target);
        return -ESRCH;
    }
    if (!sig_may_send(me, target)) {
        task_put(target);
        return -EPERM;
    }
    if (sig)
        signal_send(target, (int)sig);
    task_put(target);
    return 0;
}

/* rt_sigqueueinfo(pid, sig, info): send a signal carrying a user siginfo_t.
 * Real-time signals are queued with their si_value; other signals are sent
 * with the caller's identity and the supplied si_code. Linux semantics:
 * -EAGAIN when the target's real-time queue is full, -EINVAL for a signal
 * out of range or a bad info pointer (the caller may pass NULL when only
 * sending the signal number). */
long sys_rt_sigqueueinfo(s64 pid, s64 sig, const struct siginfo_t *uinfo)
{
    struct task *me = current_task();
    struct task *target;
    struct siginfo_t info;
    long rc;

    if (!me || pid <= 0 || (u64)pid > 0xffffffffULL)
        return -ESRCH;
    if (sig <= 0 || sig >= NSIG)
        return -EINVAL;

    target = task_find_by_pid((u32)pid);
    if (!target)
        return -ESRCH;
    if (target->state == TASK_ZOMBIE || target->state == TASK_DEAD) {
        task_put(target);
        return -ESRCH;
    }
    if (!sig_may_send(me, target)) {
        task_put(target);
        return -EPERM;
    }

    memset(&info, 0, sizeof(info));
    if (uinfo) {
        if (copy_from_user(&info, (u64)(uintptr_t)uinfo, sizeof(info)) < 0) {
            task_put(target);
            return -EFAULT;
        }
    }
    info.si_signo = (int)sig;
    info.si_pid = (int)me->pid;
    info.si_uid = (int)me->cred.uid;
    if (!info.si_code)
        info.si_code = SI_QUEUE;

    /* Real-time signals queue; a full queue is EAGAIN. */
    if (sig >= SIGRTMIN && sig <= SIGRTMAX) {
        rc = sigrt_push(target, (int)sig, &info);
        if (rc == 0)
            signal_wake(target);
        task_put(target);
        return rc;
    }

    signal_send_from(target, (int)sig, (u32)me->pid, (u32)me->cred.uid);
    task_put(target);
    return 0;
}

long sys_rt_sigaction(int sig, u64 act, u64 oact, u64 sigsetsize)
{
    struct task *t = current_task();
    struct kernel_sigaction ka;

    if (!t)
        return -ESRCH;
    if (sigsetsize != sizeof(sigset_t))
        return -EINVAL;
    if (!sig_in_range(sig))
        return -EINVAL;
    if (act && (SIG_BIT(sig) & SIG_UNBLOCKABLE))
        return -EINVAL;

    if (act) {
        if (copy_from_user(&ka, act, sizeof(ka)) < 0)
            return -EFAULT;
        if (ka.sa_handler > SIGACT_IGN && ka.sa_handler >= USER_ADDR_LIMIT)
            return -EINVAL;
    }
    if (oact && copy_to_user(oact, &t->sig_actions[sig], sizeof(ka)) < 0)
        return -EFAULT;
    if (act)
        t->sig_actions[sig] = ka;
    return 0;
}

long sys_rt_sigprocmask(int how, u64 set, u64 oset, u64 sigsetsize)
{
    struct task *t = current_task();
    u64 new_set = 0;
    u64 blocked;

    if (!t)
        return -ESRCH;
    if (sigsetsize != sizeof(sigset_t))
        return -EINVAL;
    if (set) {
        if (copy_from_user(&new_set, set, sizeof(new_set)) < 0)
            return -EFAULT;
        if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK)
            return -EINVAL;
    }
    if (oset && copy_to_user(oset, &t->sig_mask, sizeof(u64)) < 0)
        return -EFAULT;
    if (!set)
        return 0;

    blocked = t->sig_mask;
    if (how == SIG_BLOCK)
        blocked |= new_set;
    else if (how == SIG_UNBLOCK)
        blocked &= ~new_set;
    else
        blocked = new_set;
    t->sig_mask = blocked & ~SIG_UNBLOCKABLE;
    return 0;
}

long sys_rt_sigpending(u64 set, u64 sigsetsize)
{
    struct task *t = current_task();
    u64 pending;

    if (!t)
        return -ESRCH;
    if (sigsetsize != sizeof(sigset_t))
        return -EINVAL;
    pending = __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST);
    if (copy_to_user(set, &pending, sizeof(pending)) < 0)
        return -EFAULT;
    return 0;
}

void signal_exec_reset(struct task *t)
{
    for (int sig = 1; sig < NSIG; sig++) {
        if (t->sig_actions[sig].sa_handler <= SIGACT_IGN)
            continue;
        memset(&t->sig_actions[sig], 0, sizeof(t->sig_actions[sig]));
    }
}
