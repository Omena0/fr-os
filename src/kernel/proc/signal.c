/*
 * signal.c - signals: dispositions, sending, delivery, stopping.
 *
 * A signal is sent to a thread or to a process. Each has its pending signals in a
 * struct sig_queue, and a signal to a process is taken by one thread that does not
 * block it. Stopping, continuing and dying are things a process does: they reach
 * every thread.
 *
 * A disposition is SIGACT_DFL, SIGACT_IGN, or the address of a user handler.
 * The kernel only stores them here; running a handler or taking the default
 * action happens when the task returns to user mode.
 */
#include <types.h>
#include <klog.h>
#include <mm.h>
#include <kstring.h>
#include <task.h>
#include <sched.h>
#include <process.h>
#include <interrupt.h>
#include <signals.h>
#include <syscall.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include <uapi/signal.h>
#include "signal_frame.h"

/* Signals that stop the process by default. */
#define SIG_STOP_MASK (SIG_BIT(SIGSTOP) | SIG_BIT(SIGTSTP) | \
                       SIG_BIT(SIGTTIN) | SIG_BIT(SIGTTOU))

/* Signals raised by the instruction that was running. They cannot be left
 * pending while blocked: the instruction would simply fault again. */
#define SIG_FAULT_MASK (SIG_BIT(SIGSEGV) | SIG_BIT(SIGBUS) | SIG_BIT(SIGFPE) | \
                        SIG_BIT(SIGILL) | SIG_BIT(SIGTRAP))

/* Length of the SYSCALL instruction that RIP points after. */
#define SYSCALL_INSN_BYTES 2

/* Make the interrupted system call run again when user mode resumes. */
static void sig_restart_call(struct sig_regs *r)
{
    *r->at[REG_RAX] = r->number;
    *r->at[REG_RIP] -= SYSCALL_INSN_BYTES;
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

/* These do nothing by default. SIGCONT has had its effect when it was sent. */
static bool sig_default_ignored(int sig)
{
    return sig == SIGCHLD || sig == SIGURG || sig == SIGWINCH || sig == SIGCONT;
}

/* -------------------------------------------------------- shared state ------ */

int signal_alloc(struct task *t)
{
    t->sighand = kmalloc_zeroed(sizeof(*t->sighand));
    t->process = kmalloc_zeroed(sizeof(*t->process));
    if (!t->sighand || !t->process) {
        if (t->sighand)
            kfree(t->sighand, sizeof(*t->sighand));
        if (t->process)
            kfree(t->process, sizeof(*t->process));
        return -ENOMEM;
    }
    refcount_set(&t->sighand->refs, 1);
    spinlock_init(&t->sighand->lock);
    refcount_set(&t->process->refs, 1);
    t->process->live = 1;
    t->process->exit_signal = SIGCHLD;
    sigqueue_init(&t->process->queue);
    process_timers_init(&t->process->timers);
    limits_init(&t->process->limits);
    sigqueue_init(&t->sig_queue);
    return 0;
}

static void sighand_put(struct sighand *h)
{
    if (refcount_dec_and_test(&h->refs))
        kfree(h, sizeof(*h));
}

static void process_put(struct sig_process *p)
{
    if (refcount_dec_and_test(&p->refs))
        kfree(p, sizeof(*p));
}

void signal_free(struct task *t)
{
    sighand_put(t->sighand);
    process_put(t->process);
}

static void actions_copy(struct sighand *to, struct sighand *from)
{
    u64 flags = spinlock_irqsave(&from->lock);

    memcpy(to->actions, from->actions, sizeof(to->actions));
    spinlock_unlock_irqrestore(&from->lock, flags);
}

void signal_inherit(struct task *child, struct task *parent, bool share_actions,
                    bool same_process)
{
    child->sig_mask = parent->sig_mask;
    if (share_actions) {
        sighand_put(child->sighand);
        child->sighand = parent->sighand;
        refcount_inc(&child->sighand->refs);
    } else {
        actions_copy(child->sighand, parent->sighand);
    }
    if (same_process) {
        struct sig_process *own = child->process;
        u64 flags = spinlock_irqsave(&task_all_lock);

        child->process = parent->process;
        refcount_inc(&child->process->refs);
        child->process->live++;
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        process_put(own);
    } else {
        cred_read(parent, &child->process->cred);
        child->process->umask = parent->process->umask;
        limits_copy(&child->process->limits, &parent->process->limits);
    }
}

static struct kernel_sigaction action_get(const struct task *t, int sig)
{
    u64 flags = spinlock_irqsave(&t->sighand->lock);
    struct kernel_sigaction ka = t->sighand->actions[sig];

    spinlock_unlock_irqrestore(&t->sighand->lock, flags);
    return ka;
}

static void action_set(struct task *t, int sig, const struct kernel_sigaction *ka)
{
    u64 flags = spinlock_irqsave(&t->sighand->lock);

    t->sighand->actions[sig] = *ka;
    spinlock_unlock_irqrestore(&t->sighand->lock, flags);
}

/* What delivering a signal does. */
enum sig_effect { SIG_NOTHING, SIG_STOPS, SIG_KILLS, SIG_HANDLED };

static enum sig_effect sig_effect(const struct task *t, int sig)
{
    u64 handler = __atomic_load_n(&t->sighand->actions[sig].sa_handler,
                                  __ATOMIC_ACQUIRE);

    if (handler != SIGACT_DFL && handler != SIGACT_IGN)
        return SIG_HANDLED;
    /* The instruction would only fault again, so this cannot be ignored. */
    if (sig_is_fault(sig))
        return SIG_KILLS;
    /* Nothing works without the first process, so only a fault ends it. */
    if (handler == SIGACT_IGN || sig_default_ignored(sig) || t->tgid == 1)
        return SIG_NOTHING;
    return (SIG_BIT(sig) & SIG_STOP_MASK) ? SIG_STOPS : SIG_KILLS;
}

/* The signals `t` can take now. A fault is taken even if it is blocked, and the
 * faulting thread's own queue is where it is. */
static u64 sig_deliverable(const struct task *t)
{
    return (sigqueue_pending(&t->sig_queue) & (~t->sig_mask | SIG_FAULT_MASK)) |
           (sigqueue_pending(&t->process->queue) & ~t->sig_mask);
}

/* The next signal to deliver, or 0. SIGKILL goes before everything else. */
static int sig_next(const struct task *t)
{
    u64 deliverable = sig_deliverable(t);

    if (deliverable & SIG_BIT(SIGKILL))
        return SIGKILL;
    return deliverable ? __builtin_ctzll(deliverable) + 1 : 0;
}

/* False if another thread of the process was faster. */
static bool sig_take(struct task *t, int sig, struct siginfo_t *info)
{
    if (!sigqueue_take(&t->sig_queue, sig, info) &&
        !sigqueue_take(&t->process->queue, sig, info))
        return false;
    if (info->si_code == SI_TIMER)
        process_timers_delivered(&t->process->timers, info);
    return true;
}

struct wait_queue signal_arrivals = WAIT_QUEUE_INIT(signal_arrivals);
struct wait_queue process_ends = WAIT_QUEUE_INIT(process_ends);

u64 signal_pending(void)
{
    const struct task *t = current_task();

    return sigqueue_pending(&t->sig_queue) |
           sigqueue_pending(&t->process->queue);
}

int signal_take(u64 mask, struct siginfo_t *info)
{
    for (u64 left = signal_pending() & mask; left; left &= left - 1) {
        int sig = __builtin_ctzll(left) + 1;

        if (sig_take(current_task(), sig, info))
            return sig;
    }
    return 0;
}

/* Whether another thread has ended the process, or replaced its program. */
static bool must_die(const struct task *t)
{
    const struct sig_process *p = t->process;

    return __atomic_load_n(&p->group_exit, __ATOMIC_ACQUIRE) ||
           (p->survivor && p->survivor != t);
}

static bool process_stopping(const struct task *t)
{
    return __atomic_load_n(&t->process->stop_signal, __ATOMIC_ACQUIRE) != 0;
}

bool signal_has_unblocked_action(const struct task *t)
{
    u64 deliverable;

    if (!t)
        return false;
    if (process_stopping(t) || must_die(t))
        return true;
    for (deliverable = sig_deliverable(t); deliverable;
         deliverable &= deliverable - 1)
        if (sig_effect(t, __builtin_ctzll(deliverable) + 1) != SIG_NOTHING)
            return true;
    return false;
}

/* A fatal signal ends the whole process, whichever thread takes it. */
static __noreturn void sig_terminate(int sig)
{
    process_exit_group(0, sig);
}

/* ------------------------------------------------------------- sending ------- */

/*
 * Everything in this section runs with task_all_lock held. It keeps the list of
 * threads and the parent pointers valid, and it guards the stop state of every
 * process.
 */

static bool is_thread_of(const struct task *t, const struct sig_process *p)
{
    return t->process == p && !t->detached;
}

/* Every live thread of the process `p`. */
#define for_each_thread_locked(t, p)                                          \
    list_for_each_entry(t, &task_all_list, all_node)                          \
        if (is_thread_of(t, p))

/* Wake a task out of a blocking call if it has a signal to act on. The call
 * looks at its own condition again, so a wake that was not needed is harmless. */
static void signal_wake(struct task *t)
{
    if (!signal_has_unblocked_action(t))
        return;
    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED)
        sched_wake(t);
}

/* Give every thread a chance to take what is pending for the process. */
static void wake_threads_locked(struct sig_process *p)
{
    struct task *t;

    for_each_thread_locked(t, p)
        signal_wake(t);
}

void signal_wake_waiters_locked(const struct task *parent)
{
    struct task *t;

    for_each_thread_locked(t, parent->process)
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED)
            sched_wake(t);
}

/* Drop signals that a later one cancels, wherever they are pending. */
static void discard_locked(struct sig_process *p, u64 mask)
{
    struct task *t;

    sigqueue_discard(&p->queue, mask);
    for_each_thread_locked(t, p)
        sigqueue_discard(&t->sig_queue, mask);
}

/* The thread whose id is the process id. It stays, as a zombie if it exits
 * first, until the parent has reaped the process. */
static struct task *leader_locked(const struct sig_process *p)
{
    struct task *t;

    list_for_each_entry(t, &task_all_list, all_node)
        if (t->process == p && t->pid == t->tgid)
            return t;
    return NULL;
}

/* The main thread stands for its process, and only a process with a running thread
 * counts. */
static bool is_group_member(const struct task *t, u32 pgid)
{
    return t->pgid == pgid && t->pid == t->tgid && !t->reaped &&
           t->process->live;
}

/* `ending` is a process that is about to be gone, or NULL. */
static bool group_is_orphaned_locked(u32 pgid, const struct task *ending)
{
    struct task *t;

    list_for_each_entry(t, &task_all_list, all_node) {
        const struct task *parent = t->parent;

        if (!is_group_member(t, pgid) || !parent)
            continue;
        if (ending && (t->process == ending->process ||
                       parent->process == ending->process))
            continue;
        if (parent->sid == t->sid && parent->pgid != pgid)
            return false;
    }
    return true;
}

static int send_locked(struct task *t, bool to_process,
                       const struct siginfo_t *info);

/* Tell the parent of a process what happened to it: a signal, if `sig` is not 0, and a wakeup
 * for every thread that waits for a child. */
static void notify_parent_locked(struct sig_process *p, int sig, int code, int status)
{
    struct task *leader = leader_locked(p);
    struct siginfo_t info = { .si_signo = sig, .si_code = code };
    struct task *parent = leader ? leader->parent : NULL;

    if (!parent || parent->process == p)
        return;
    info.si_pid = (int)leader->tgid;
    info.si_uid = (int)leader->process->cred.uid;
    info.si_status = status;
    if (sig && ((code != CLD_STOPPED && code != CLD_CONTINUED) ||
                !(parent->sighand->actions[SIGCHLD].sa_flags & SA_NOCLDSTOP)))
        send_locked(parent, true, &info);
    signal_wake_waiters_locked(parent);
}

/* A stopped process has a new SIGCONT: let its threads run. */
static void continue_locked(struct sig_process *p)
{
    struct task *t;

    if (!p->stop_signal)
        return;
    __atomic_store_n(&p->stop_signal, 0, __ATOMIC_RELEASE);
    if (p->stop_complete) {
        p->stop_complete = false;
        p->stop_unreported = false;
        p->continue_unreported = true;
        notify_parent_locked(p, SIGCHLD, CLD_CONTINUED, SIGCONT);
    }
    for_each_thread_locked(t, p)
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_STOPPED)
            sched_wake(t);
}

/* The thread to wake for a signal to the process: the first that does not block
 * it, which is the main thread if possible. */
static struct task *pick_thread_locked(struct sig_process *p, int sig)
{
    struct task *t;

    for_each_thread_locked(t, p)
        if (!(t->sig_mask & SIG_BIT(sig)))
            return t;
    return NULL;
}

/* Send a signal to the thread `t`, or to its process. Returns 0 or -EAGAIN. */
static int send_locked(struct task *t, bool to_process,
                       const struct siginfo_t *info)
{
    struct sig_process *p = t->process;
    int sig = info->si_signo;
    int rc;

    if (sig == SIGCONT) {
        discard_locked(p, SIG_STOP_MASK);
        continue_locked(p);
    } else if (SIG_BIT(sig) & SIG_STOP_MASK) {
        discard_locked(p, SIG_BIT(SIGCONT));
    }

    rc = sigqueue_add(to_process ? &p->queue : &t->sig_queue, info,
                      sig < SIGRTMIN || limits_allow_signal_locked(t));
    if (rc < 0)
        return rc;
    wait_queue_wake(&signal_arrivals);
    if (to_process)
        t = pick_thread_locked(p, sig);
    if (!t)
        return 0;       /* taken when a thread unblocks it */
    if (sig == SIGKILL &&
        __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_STOPPED)
        sched_wake(t);
    else
        signal_wake(t);
    return 0;
}

static struct siginfo_t info_from(const struct task *sender, int sig, int code)
{
    return (struct siginfo_t){
        .si_signo = sig,
        .si_code = code,
        .si_pid = sender ? (int)sender->tgid : 0,
        .si_uid = sender ? (int)sender->process->cred.uid : 0,
    };
}

void signal_send_info(struct task *t, const struct siginfo_t *info)
{
    u64 flags = spinlock_irqsave(&task_all_lock);

    send_locked(t, false, info);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
}

void signal_send(struct task *t, int sig)
{
    struct siginfo_t info = info_from(current_task(), sig, SI_USER);

    if (t && sig_in_range(sig))
        signal_send_info(t, &info);
}

void signal_send_to_process(struct sig_process *p, const struct siginfo_t *info)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct task *leader = leader_locked(p);

    if (leader && p->live)
        send_locked(leader, true, info);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
}

static struct task *thread_locked(struct sig_process *p, u32 tid)
{
    struct task *t;

    for_each_thread_locked(t, p)
        if (t->tid == tid)
            return t;
    return NULL;
}

void signal_send_to_thread(struct sig_process *p, u32 tid, const struct siginfo_t *info)
{
    struct task *t;
    u64 flags;

    if (!tid) {
        signal_send_to_process(p, info);
        return;
    }
    flags = spinlock_irqsave(&task_all_lock);
    t = thread_locked(p, tid);
    if (t)
        send_locked(t, false, info);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
}

bool signal_is_queued(struct sig_process *p, u32 tid, int sig)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct task *t = tid ? thread_locked(p, tid) : NULL;
    bool queued = (!tid || t) &&
                  (sigqueue_pending(t ? &t->sig_queue : &p->queue) & SIG_BIT(sig));

    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return queued;
}

/* ------------------------------------------------------- stop and exit ------ */

/* The stop is complete, and the parent hears of it, when the last thread that
 * was still running has stopped or exited. */
static void stop_check_locked(struct sig_process *p)
{
    struct task *t;

    if (!p->stop_signal || p->stop_complete || !p->live)
        return;
    for_each_thread_locked(t, p)
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != TASK_STOPPED)
            return;
    p->stop_complete = true;
    p->stop_unreported = true;
    p->continue_unreported = false;
    notify_parent_locked(p, SIGCHLD, CLD_STOPPED, p->stop_signal);
}

/* While the process is stopped, keep the current thread off the CPU. Other
 * wakeups than SIGCONT and SIGKILL do not end that. */
static void stop_current(struct task *t)
{
    struct sig_process *p = t->process;

    while (process_stopping(t) && !must_die(t)) {
        u64 flags = spinlock_irqsave(&task_all_lock);

        if (!p->stop_signal || must_die(t) ||
            (sig_deliverable(t) & SIG_BIT(SIGKILL))) {
            spinlock_unlock_irqrestore(&task_all_lock, flags);
            return;
        }
        /* Off the run queue before the parent is told, or its SIGCONT could
         * come too early to have an effect. */
        __atomic_store_n(&t->state, TASK_STOPPED, __ATOMIC_RELEASE);
        sched_remove(t);
        stop_check_locked(p);
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        schedule();
    }
}

/* The default action of a stop signal: every thread of the process stops. */
static void stop_process(struct task *t, int sig)
{
    struct sig_process *p = t->process;
    u64 flags = spinlock_irqsave(&task_all_lock);

    if (sig != SIGSTOP && group_is_orphaned_locked(t->pgid, NULL)) {
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        return;
    }
    if (!p->stop_signal) {
        p->stop_complete = false;
        __atomic_store_n(&p->stop_signal, sig, __ATOMIC_RELEASE);
        wake_threads_locked(p);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    stop_current(t);
}

/* A stopped group that nobody can continue any more is told to end. */
static void end_stopped_group_locked(u32 pgid, const struct task *ending)
{
    struct siginfo_t hup = info_from(NULL, SIGHUP, SI_USER);
    struct siginfo_t cont = info_from(NULL, SIGCONT, SI_USER);
    bool stopped = false;
    struct task *t;

    list_for_each_entry(t, &task_all_list, all_node)
        if (is_group_member(t, pgid) && t->process->stop_signal)
            stopped = true;
    if (!stopped || !group_is_orphaned_locked(pgid, ending))
        return;
    list_for_each_entry(t, &task_all_list, all_node) {
        if (!is_group_member(t, pgid) || t->process == ending->process)
            continue;
        send_locked(t, true, &hup);
        send_locked(t, true, &cont);
    }
}

void signal_orphaned_groups_locked(struct task *t)
{
    struct task *child;

    end_stopped_group_locked(t->pgid, t);
    list_for_each_entry(child, &t->children, sibling)
        if (child->sid == t->sid && child->pgid != t->pgid)
            end_stopped_group_locked(child->pgid, t);
}

/* Nobody will wait for `t`: take it off its parent's list. */
static int disown_locked(struct task *t, struct task **unwanted)
{
    if (list_empty(&t->sibling))
        return 0;
    list_del_init(&t->sibling);
    t->reaped = true;
    *unwanted = t;
    return 1;
}

/* For a process without a live thread. */
static void report_exit_locked(const struct task *leader)
{
    struct sig_process *p = leader->process;

    if (p->group_exit && p->term_signal)
        notify_parent_locked(p, p->exit_signal, CLD_KILLED, p->term_signal);
    else
        notify_parent_locked(p, p->exit_signal, CLD_EXITED,
                             (p->group_exit ? p->exit_code : leader->exit_code) & 0xff);
}

void signal_parent_ended_locked(struct task *child, const struct task *old)
{
    struct sig_process *p = child->process;
    int sig = __atomic_load_n(&p->parent_death_signal, __ATOMIC_ACQUIRE);

    if (child->pid != child->tgid || p == old->process)
        return;         /* a thread, and not a process */
    if (child->parent && child->parent->process != old->process)
        p->exit_signal = SIGCHLD;   /* the new parent did not choose another one */
    if (!p->live) {
        if (child->parent && child->parent->process != old->process)
            report_exit_locked(child);
    } else if (sig) {
        struct siginfo_t info = info_from(old, sig, SI_USER);

        send_locked(child, true, &info);
    }
}

int signal_exit_locked(struct task *t, struct task *unwanted[2])
{
    struct sig_process *p = t->process;
    const struct kernel_sigaction *chld;
    struct task *leader;
    int n = 0;

    /* Nobody waits for a thread: pthread_join() looks at the word of set_tid_address().
     * But the main one stands for the process. */
    if (t->pid != t->tgid)
        n = disown_locked(t, unwanted);

    if (--p->live) {
        /* This thread may have been woken for a signal it now leaves behind. */
        stop_check_locked(p);
        wake_threads_locked(p);
        if (p->live == 1 && p->survivor)
            sched_wake(p->survivor);
        return n;
    }

    wait_queue_wake(&process_ends);
    leader = leader_locked(p);
    if (!leader || !leader->parent || leader->parent->process == p)
        return n;
    report_exit_locked(leader);

    /* A parent that ignores SIGCHLD does not want to wait for its children. */
    chld = &leader->parent->sighand->actions[SIGCHLD];
    if (p->exit_signal == SIGCHLD &&
        (chld->sa_handler == SIGACT_IGN || (chld->sa_flags & SA_NOCLDWAIT)))
        n += disown_locked(leader, unwanted + n);
    return n;
}

/* Every thread looks at must_die() when it wakes or returns to user mode. */
static void wake_to_die_locked(struct sig_process *p)
{
    struct task *t;

    wake_threads_locked(p);
    for_each_thread_locked(t, p)
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_STOPPED)
            sched_wake(t);
}

void signal_end_group(struct task *me, int code, int term_signal)
{
    struct sig_process *p = me->process;
    u64 flags = spinlock_irqsave(&task_all_lock);

    if (!p->group_exit) {
        p->exit_code = code;
        p->term_signal = term_signal;
        __atomic_store_n(&p->group_exit, true, __ATOMIC_RELEASE);
        wake_to_die_locked(p);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
}

void signal_end_other_threads(struct task *me)
{
    struct sig_process *p = me->process;
    u64 flags = spinlock_irqsave(&task_all_lock);

    if (!p->survivor) {
        p->survivor = me;
        wake_to_die_locked(p);
    }
    while (p->live > 1 && !must_die(me)) {
        sched_prepare_block_current();
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        schedule();
        flags = spinlock_irqsave(&task_all_lock);
    }
    if (p->survivor == me)
        p->survivor = NULL;
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    /* Another thread was faster to end the process or to call execve. */
    if (must_die(me))
        task_exit_current(p->exit_code);
}

static void enter_handler(struct task *t, int sig, const struct kernel_sigaction *ka,
                          const struct siginfo_t *info, struct sig_regs *r)
{
    u64 mask = t->sig_mask_temporary ? t->sig_mask_saved : t->sig_mask;

    if (!signal_frame_push(t, sig, ka, info, mask, r))
        sig_terminate(SIGSEGV);
    t->sig_mask_temporary = false;
    t->sig_mask |= ka->sa_mask;
    if (!(ka->sa_flags & SA_NODEFER))
        t->sig_mask |= SIG_BIT(sig);
    t->sig_mask &= ~SIG_UNBLOCKABLE;
    if (ka->sa_flags & SA_RESETHAND)
        action_set(t, sig, &(struct kernel_sigaction){ 0 });
}

bool signal_interrupted(void)
{
    struct task *t = current_task();

    if (!t)
        return false;
    for (;;) {
        struct siginfo_t info;
        enum sig_effect effect;
        int sig;

        stop_current(t);
        if (must_die(t))
            return true;
        sig = sig_next(t);
        if (!sig)
            return false;
        effect = sig_effect(t, sig);
        if (effect == SIG_HANDLED || effect == SIG_KILLS)
            return true;
        /* Everything else is dealt with here, and the wait goes on. */
        if (sig_take(t, sig, &info) && effect == SIG_STOPS)
            stop_process(t, sig);
    }
}

static void wait_mask_restore(struct task *t)
{
    if (t->sig_mask_temporary)
        t->sig_mask = t->sig_mask_saved;
    t->sig_mask_temporary = false;
}

long signal_wait_mask_begin(u64 umask, u64 sigsetsize)
{
    struct task *t = current_task();
    u64 mask;

    if (!umask)
        return 0;
    if (sigsetsize != sizeof(mask))
        return -EINVAL;
    if (copy_from_user(&mask, umask, sizeof(mask)) < 0)
        return -EFAULT;
    t->sig_mask_saved = t->sig_mask;
    t->sig_mask_temporary = true;
    t->sig_mask = mask & ~SIG_UNBLOCKABLE;
    return 0;
}

long signal_wait_mask_end(long result)
{
    if (result != -EINTR)
        wait_mask_restore(current_task());
    return result;
}

long sys_rt_sigsuspend(u64 umask, u64 sigsetsize)
{
    struct waiter waiter;
    long rc = umask ? signal_wait_mask_begin(umask, sigsetsize) : -EFAULT;

    if (rc < 0)
        return rc;
    waiter_init(&waiter);
    while (!signal_interrupted())
        waiter_sleep(&waiter, WAIT_FOREVER);
    return signal_wait_mask_end(-EINTR);
}

bool signal_is_discarded(const struct task *t, int sig)
{
    return (t->sig_mask & SIG_BIT(sig)) ||
           t->sighand->actions[sig].sa_handler == SIGACT_IGN;
}

bool signal_ends_process(const struct task *t, int sig)
{
    return signal_is_discarded(t, sig) || t->sighand->actions[sig].sa_handler == SIGACT_DFL;
}

/* Whether signal_deliver() has something to do, which is rare. */
static bool has_news(const struct task *t)
{
    return sig_next(t) || t->sig_mask_temporary || process_stopping(t) || must_die(t);
}

static void signal_deliver(struct task *t, struct sig_regs *r)
{
    for (;;) {
        struct kernel_sigaction ka;
        struct siginfo_t info;
        enum sig_effect effect;
        int sig;

        stop_current(t);
        if (must_die(t))
            task_exit_current(t->process->exit_code);
        sig = sig_next(t);
        if (!sig && t->sig_mask_temporary) {
            /* The wait has ended without a handler. */
            wait_mask_restore(t);
            continue;
        }
        if (!sig) {
            if (r->restart)
                sig_restart_call(r);
            return;
        }
        effect = sig_effect(t, sig);
        if (!sig_take(t, sig, &info) || effect == SIG_NOTHING)
            continue;
        if (effect == SIG_KILLS)
            sig_terminate(sig);
        if (effect == SIG_STOPS) {
            /* Returns when SIGCONT or SIGKILL has resumed the process. */
            stop_process(t, sig);
            continue;
        }

        ka = action_get(t, sig);
        if (r->restart) {
            if (ka.sa_flags & SA_RESTART)
                sig_restart_call(r);
            else
                *r->at[REG_RAX] = (u64)-EINTR;
        }
        enter_handler(t, sig, &ka, &info, r);
        return;
    }
}

void signal_deliver_syscall(struct syscall_regs *regs, u64 number)
{
    bool restart = (s64)regs->rax == -ERESTARTSYS;
    struct task *t = current_task();

    if (t && (restart || has_news(t)))
        signal_deliver(t, &(struct sig_regs){ SIG_REGS_OF(regs), restart, number });
}

void signal_deliver_interrupt(struct interrupt_frame *frame)
{
    struct task *t = current_task();

    if (t && has_news(t))
        signal_deliver(t, &(struct sig_regs){ .at = SIG_REGS_OF(frame) });
}

/* SIGCONT is for everybody in the session: a shell has to be able to continue a program that
 * runs as somebody else. */
static bool sig_may_send(const struct task *from, const struct task *to, int sig)
{
    const struct cred *me = &from->process->cred, *other = &to->process->cred;

    return capable(CAP_KILL) || from->process == to->process ||
           me->euid == other->uid || me->euid == other->suid ||
           me->uid == other->uid || me->uid == other->suid ||
           (sig == SIGCONT && from->sid == to->sid);
}

/*
 * kill(2). pid > 0 names one process; pid == 0 the caller's process group;
 * pid < -1 the group -pid; pid == -1 every process except the caller and init.
 * Signal 0 checks that the target exists and may be signalled, and sends
 * nothing. Each process gets the signal once, for whichever thread takes it.
 */
long sys_kill(s64 pid, s64 sig)
{
    struct task *me = current_task();
    struct siginfo_t info;
    struct task *t;
    u64 flags;
    long rc = -ESRCH;

    if (!me)
        return -ESRCH;
    if (sig < 0 || sig >= NSIG)
        return -EINVAL;
    info = info_from(me, (int)sig, SI_USER);

    flags = spinlock_irqsave(&task_all_lock);
    list_for_each_entry(t, &task_all_list, all_node) {
        bool hit;

        if (t->reaped)
            continue;
        if (pid > 0)            /* the id of any thread names its process */
            hit = t->pid == (u32)pid;
        else if (t->pid != t->tgid || !t->process->live)
            hit = false;
        else if (pid == -1)
            hit = t->pid != 1 && t->tgid != me->tgid;
        else
            hit = t->pgid == (pid == 0 ? me->pgid : (u32)-pid);
        if (!hit)
            continue;
        if (!sig_may_send(me, t, (int)sig)) {
            if (rc != 0)
                rc = -EPERM;
            continue;
        }
        rc = 0;
        if (sig)
            send_locked(t, true, &info);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return rc;
}

/* The terminal's way to send ^C, ^\ and ^Z. The kernel is the sender, so si_pid
 * and si_uid are 0. */
long signal_group(u32 pgid, int sig)
{
    struct siginfo_t info = info_from(NULL, sig, SI_USER);
    struct task *t;
    u64 flags;
    long matched = 0;

    if (sig && !sig_in_range(sig))
        return -EINVAL;

    flags = spinlock_irqsave(&task_all_lock);
    list_for_each_entry(t, &task_all_list, all_node) {
        if (!is_group_member(t, pgid))
            continue;
        matched++;
        if (sig)
            send_locked(t, true, &info);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return matched;
}

u32 signal_group_session(u32 pgid)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct task *t;
    u32 sid = 0;

    list_for_each_entry(t, &task_all_list, all_node) {
        if (is_group_member(t, pgid)) {
            sid = t->sid;
            break;
        }
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return sid;
}

bool signal_group_is_orphaned(u32 pgid)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    bool orphaned = group_is_orphaned_locked(pgid, NULL);

    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return orphaned;
}

/* Find the thread `tid` and send it, or its process, a signal. info->si_signo 0
 * only checks. */
static long send_to_tid(s64 tid, bool to_process, const struct siginfo_t *info)
{
    struct task *me = current_task();
    struct task *t;
    long rc = -ESRCH;
    u64 flags;

    if (!me || tid <= 0 || (u64)tid > 0xffffffffULL)
        return -ESRCH;
    flags = spinlock_irqsave(&task_all_lock);
    list_for_each_entry(t, &task_all_list, all_node) {
        if (t->tid != (u32)tid || t->reaped)
            continue;
        if (to_process ? t->process->live == 0 : t->detached)
            break;
        rc = sig_may_send(me, t, info->si_signo) ? 0 : -EPERM;
        if (rc == 0 && info->si_signo)
            rc = send_locked(t, to_process, info);
        break;
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return rc;
}

/* Send a signal to one thread. */
long sys_tkill(s64 tid, s64 sig)
{
    struct siginfo_t info;

    if (sig < 0 || sig >= NSIG)
        return -EINVAL;
    info = info_from(current_task(), (int)sig, SI_TKILL);
    return send_to_tid(tid, false, &info);
}

/* What a program sends along with a signal: its si_code and si_value. The sender's identity is
 * always the real one. `uinfo` may be 0. */
static long queued_info(s64 sig, u64 uinfo, struct siginfo_t *info)
{
    struct siginfo_t from;

    *info = info_from(current_task(), (int)sig, SI_QUEUE);
    if (!uinfo)
        return 0;
    if (copy_from_user(&from, uinfo, sizeof(from)) < 0)
        return -EFAULT;
    if (from.si_code)
        info->si_code = from.si_code;
    info->si_errno = from.si_errno;
    info->si_value = from.si_value;
    return 0;
}

/* rt_sigqueueinfo(pid, sig, info). -EAGAIN if the queue of real-time signals is full. */
long sys_rt_sigqueueinfo(s64 pid, s64 sig, const struct siginfo_t *uinfo)
{
    struct siginfo_t info;
    long rc;

    if (sig <= 0 || sig >= NSIG)
        return -EINVAL;
    rc = queued_info(sig, (u64)uinfo, &info);
    return rc < 0 ? rc : send_to_tid(pid, true, &info);
}

long signal_send_checked(struct task *leader, s64 sig, u64 uinfo)
{
    struct siginfo_t info = info_from(current_task(), (int)sig, SI_USER);
    long rc = 0;
    u64 flags;

    if (sig < 0 || sig >= NSIG)
        return -EINVAL;
    if (uinfo && (rc = queued_info(sig, uinfo, &info)) < 0)
        return rc;
    flags = spinlock_irqsave(&task_all_lock);
    if (leader->reaped)
        rc = -ESRCH;
    else if (!sig_may_send(current_task(), leader, (int)sig))
        rc = -EPERM;
    else if (sig && leader->process->live)
        rc = send_locked(leader, true, &info);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return rc;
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
        if (ka.sa_handler > SIGACT_IGN && ka.sa_handler >= USER_ADDRESS_MAX)
            return -EINVAL;
    }
    if (oact) {
        struct kernel_sigaction old = action_get(t, sig);

        if (copy_to_user(oact, &old, sizeof(old)) < 0)
            return -EFAULT;
    }
    if (act) {
        action_set(t, sig, &ka);
        /* Ignoring a signal also drops one that is pending, even if blocked. */
        if (sig_effect(t, sig) == SIG_NOTHING) {
            u64 flags = spinlock_irqsave(&task_all_lock);

            discard_locked(t->process, SIG_BIT(sig));
            spinlock_unlock_irqrestore(&task_all_lock, flags);
        }
    }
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
    /* A signal this thread was woken for may now be another thread's to take. */
    if (sigqueue_pending(&t->process->queue) & t->sig_mask) {
        u64 flags = spinlock_irqsave(&task_all_lock);

        wake_threads_locked(t->process);
        spinlock_unlock_irqrestore(&task_all_lock, flags);
    }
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
    pending = (sigqueue_pending(&t->sig_queue) |
               sigqueue_pending(&t->process->queue)) & t->sig_mask;
    if (copy_to_user(set, &pending, sizeof(pending)) < 0)
        return -EFAULT;
    return 0;
}

void signal_drop_handlers(struct task *t)
{
    struct sighand *h = t->sighand;

    for (int sig = 1; sig < NSIG; sig++)
        if (h->actions[sig].sa_handler > SIGACT_IGN)
            memset(&h->actions[sig], 0, sizeof(h->actions[sig]));
}

void signal_exec_reset(struct task *t)
{
    struct sighand *h = t->sighand;

    /* A task created with CLONE_SIGHAND keeps the old program's actions. */
    if (refcount_read(&h->refs) > 1) {
        struct sighand *own = kmalloc_zeroed(sizeof(*own));
        u64 flags;

        if (!own)
            sig_terminate(SIGKILL);     /* the old program is already gone */
        refcount_set(&own->refs, 1);
        spinlock_init(&own->lock);
        actions_copy(own, h);
        flags = spinlock_irqsave(&task_all_lock);
        t->sighand = own;
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        sighand_put(h);
    }
    signal_drop_handlers(t);
    t->process->exit_signal = SIGCHLD;

    /* The alternate stack was in the old address space. */
    t->ss_sp = 0;
    t->ss_size = 0;
}
