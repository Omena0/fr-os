/*
 * signals.h - signals: dispositions, sending, delivery, stopping.
 */
#ifndef SIGNALS_H
#define SIGNALS_H

#include <cred.h>
#include <types.h>
#include <process_timers.h>
#include <limits.h>
#include <sigqueue.h>
#include <task.h>
#include <waitqueue.h>

#define SIG_UNBLOCKABLE (SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP))

struct syscall_regs;
struct interrupt_frame;

/* What a program wants done with each signal. Shared by the tasks that clone(2)
 * created with CLONE_SIGHAND, which includes the threads of a process. */
struct sighand {
    refcount_t refs;
    spinlock_t lock;
    struct kernel_sigaction actions[NSIG];
};

/* What the threads of a process share about its signals and its end. Everything
 * but the queue and the timers is guarded by task_all_lock. */
struct sig_process {
    refcount_t refs;            /* one for each struct task */
    struct sig_queue queue;     /* sent to the process, for any thread */
    struct process_timers timers;   /* has its own locks */
    u32 live;                   /* threads that have not exited */

    int stop_signal;            /* what stops the process, or 0 */
    bool stop_complete;         /* every thread has stopped */
    bool stop_unreported;       /* wait4 has yet to report the stop */
    bool continue_unreported;   /* the same for being continued */

    bool group_exit;            /* ends as a whole, for this reason: */
    int exit_code;
    int term_signal;            /* or 0 */
    struct task *survivor;      /* the thread that ends the others by execve */
    int exit_signal;            /* for the parent when it ends: SIGCHLD, another one or 0 */

    /* Set by prctl(2), on no lock. */
    int parent_death_signal;    /* to get when the parent ends, or 0 */
    bool child_subreaper;       /* takes the orphans among its descendants */

    struct cred cred;           /* only with the functions in cred.h */
    u32 umask;                  /* permissions that new files do not get */
    struct limits limits;       /* see limits.h */

    /* See usage.h. */
    struct usage usage;
    struct usage usage_children;
};

/* Give a new task its own state / drop it with the last reference to the task. */
int signal_alloc(struct task *t);
void signal_free(struct task *t);

/* Set up the child of fork or clone: whether it shares the parent's
 * dispositions, and whether it is a thread of the same process. The child must
 * be sure to run after this, because it counts as live. */
void signal_inherit(struct task *child, struct task *parent, bool share_actions,
                    bool same_process);
/* No signal has a handler any more. */
void signal_drop_handlers(struct task *t);

/*
 * A thread is never ended from outside. It is woken, leaves the system call it is
 * in as it would for any signal, and exits on its way back to user mode. So a
 * blocking call always gets to clean up after itself.
 *
 * signal_end_group() tells every thread of a process to do that, the calling one
 * included. If the process is ending already, the first reason stands.
 * signal_end_other_threads() is for execve: it returns when only the caller is
 * left.
 */
void signal_end_group(struct task *me, int code, int term_signal);
void signal_end_other_threads(struct task *me);

/*
 * Account for a thread that has become a zombie, and tell the parent when it was
 * the last one of its process. A task that nobody will wait for is taken off the
 * child list and stored in unwanted[]: the caller drops that list's reference
 * after unlocking. Returns how many there are, at most 2. Called with
 * task_all_lock held.
 */
int signal_exit_locked(struct task *t, struct task *unwanted[2]);

/* Wake every thread of `parent`'s process that may be waiting for a child.
 * Called with task_all_lock held. */
void signal_wake_waiters_locked(const struct task *parent);

/* `child` has a new parent, because the thread `old` has ended: send what it asked
 * for with PR_SET_PDEATHSIG, and tell the new parent if the child has ended already.
 * Called with task_all_lock held. */
void signal_parent_ended_locked(struct task *child, const struct task *old);

long sys_rt_sigaction(int sig, u64 act, u64 oact, u64 sigsetsize);
long sys_rt_sigprocmask(int how, u64 set, u64 oset, u64 sigsetsize);
long sys_rt_sigpending(u64 set, u64 sigsetsize);
long sys_rt_sigreturn(struct syscall_regs *regs);
long sys_kill(s64 pid, s64 sig);
long sys_tkill(s64 tid, s64 sig);
long sys_rt_sigqueueinfo(s64 pid, s64 sig, const struct siginfo_t *uinfo);

/* Send `sig` to a process group from the kernel, or only count its members if
 * `sig` is 0. Returns how many there are. Callable from interrupt context. */
long signal_group(u32 pgid, int sig);

/* The session of a process group, or 0 if the group has no members. */
u32 signal_group_session(u32 pgid);

/*
 * A process group is orphaned when no member has a parent in another group of the
 * same session. Such a parent is a shell, which could continue a stopped group.
 * The terminal's stop signals have no effect on an orphaned group.
 */
bool signal_group_is_orphaned(u32 pgid);

/* The process of `t` is ending. Send SIGHUP and SIGCONT to the stopped groups that
 * lose their last such parent with it. Called with task_all_lock held, when the
 * children still belong to `t`. */
void signal_orphaned_groups_locked(struct task *t);

/* `rsp` is the stack pointer of the program, which tells whether it is on the alternate stack. */
long sys_sigaltstack(u64 user_new, u64 user_old, u64 rsp);

/* Send a signal to one thread, from the current task. Delivery happens on the
 * way back to user mode, never here, so this is safe from interrupt context.
 * Takes task_all_lock. */
void signal_send(struct task *t, int sig);
void signal_send_info(struct task *t, const struct siginfo_t *info);

/* An exception that is the fault of the program, as its signal. `address` and `error` are those of
 * a page fault: what it was about, and what mm_handle_fault() says. */
void signal_exception(const struct interrupt_frame *f, u64 address, long error);

/* Send a signal to a process, with what is known about it. Also for interrupt
 * context. */
void signal_send_to_process(struct sig_process *p, const struct siginfo_t *info);

/* For a timer: the same, or only to the thread `tid` of the process if that is not 0. Nothing
 * happens if that thread has ended. */
void signal_send_to_thread(struct sig_process *p, u32 tid, const struct siginfo_t *info);
/* Whether the signal waits there to be taken. */
bool signal_is_queued(struct sig_process *p, u32 tid, int sig);

/* As the current process would with kill(2), or with rt_sigqueueinfo(2) if `uinfo` is not 0.
 * `leader` stands for the process. */
long signal_send_checked(struct task *leader, s64 sig, u64 uinfo);

/* Woken when a process ends. */
extern struct wait_queue process_ends;

/* What is pending for the current task, blocked or not, and taking the first of `mask`
 * without delivering it. Returns the signal, or 0 if there is none. */
u64 signal_pending(void);
int signal_take(u64 mask, struct siginfo_t *info);

/* Woken for every signal that is sent to anyone. One queue for all, because a
 * descriptor of signalfd(2) can outlive the process that opened it. */
extern struct wait_queue signal_arrivals;

/* Whether `t` has a signal to act on. Usable under any lock, but it counts a
 * signal that only stops the task: use it to decide not to block, and then
 * signal_interrupted() with the locks dropped. */
bool signal_has_unblocked_action(const struct task *t);

/*
 * Called by a blocking system call after it wakes, without any lock held. A
 * signal that stops the task does so right here, and the call goes on waiting
 * when it is continued. Returns true when the call has to end because a handler
 * will run or the task will die.
 *
 * The call then returns -ERESTARTSYS if it can be repeated from the start, or
 * -EINTR if it cannot, for example because it has a time limit.
 */
bool signal_interrupted(void);

/*
 * Let a call wait with a signal mask of its own. signal_wait_mask_begin() installs the
 * mask at `umask`, or does nothing if that is 0, and signal_wait_mask_end() is given
 * the result of the wait and returns it. After -EINTR the mask stays in place until
 * the signal has been delivered, because the old one may block it.
 */
long signal_wait_mask_begin(u64 umask, u64 sigsetsize);
long signal_wait_mask_end(long result);

/* Wait for a signal with the mask at `umask`. Always returns an error. */
long sys_rt_sigsuspend(u64 umask, u64 sigsetsize);

/* Never seen by a program: becomes -EINTR, or a repeat of the call if the
 * handler has SA_RESTART. */
#define ERESTARTSYS 512

/* Whether `t` blocks or ignores `sig`. */
bool signal_is_discarded(const struct task *t, int sig);

/* Whether one for an exception ends the process. It does if there is no handler, and also if it
 * is blocked or ignored, as the program cannot go on. */
bool signal_ends_process(const struct task *t, int sig);

/* Called on the way back to user mode, after the syscall has produced its
 * return value in regs->rax and before the return path reads the registers. */
void signal_deliver_syscall(struct syscall_regs *regs, u64 number);
void signal_deliver_interrupt(struct interrupt_frame *frame);

/* execve: caught signals return to SIG_DFL, ignored ones stay ignored, and there
 * is no alternate stack. The blocked and pending sets survive the exec, as they do in POSIX. */
void signal_exec_reset(struct task *t);

#endif /* SIGNALS_H */
