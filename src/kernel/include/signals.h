/*
 * signals.h - signal dispositions, the blocked mask and the pending set.
 */
#ifndef SIGNALS_H
#define SIGNALS_H

#include <types.h>

#define SIG_BIT(sig) (1ULL << ((sig) - 1))
#define SIG_UNBLOCKABLE (SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP))

struct task;
struct syscall_regs;
struct interrupt_frame;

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
long sys_sigaltstack(const struct sigaltstack *user_ss,
                     const struct sigaltstack *user_oss);

/* Mark a signal pending on a task. Delivery happens on the way back to user
 * mode, never here, so this is safe from interrupt context. */
void signal_send(struct task *t, int sig);
void signal_send_from(struct task *t, int sig, u32 sender_pid, u32 sender_uid);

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

/* Never seen by a program: becomes -EINTR, or a repeat of the call if the
 * handler has SA_RESTART. */
#define ERESTARTSYS 512

/* Whether `t` blocks or ignores `sig`. */
bool signal_is_discarded(const struct task *t, int sig);

/* Called on the way back to user mode, after the syscall has produced its
 * return value in regs->rax and before the return path reads the registers. */
void signal_deliver_syscall(struct syscall_regs *regs, u64 number);
void signal_deliver_interrupt(struct interrupt_frame *frame);

/* Called from the interrupt exit stub, after interrupt_dispatch and before the
 * frame is restored, to apply a redirect that delivery recorded. */
void signal_apply_resume(struct interrupt_frame *frame);

/* execve: caught signals return to SIG_DFL, ignored ones stay ignored. The
 * blocked and pending sets survive the exec, as they do in POSIX. */
void signal_exec_reset(struct task *t);

#endif /* SIGNALS_H */
