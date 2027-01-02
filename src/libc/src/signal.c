/*
 * signal.c - sigaction, the signal mask, and the set helpers.
 */
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "thread_impl.h"

extern int sys_rt_sigaction(int sig, const struct kernel_sigaction *act, struct kernel_sigaction *oact);
extern int sys_rt_sigprocmask(int how, const sigset_t *set, sigset_t *oset);
extern int sys_rt_sigpending(sigset_t *set);
extern int sys_rt_sigsuspend(const sigset_t *mask);
extern int sys_rt_sigtimedwait(const sigset_t *set, siginfo_t *info,
                               const struct timespec *timeout);
extern int sys_kill(pid_t pid, int sig);
extern int sys_tkill(pid_t tid, int sig);
extern int sys_sigaltstack(const stack_t *ss, stack_t *oss);
extern int sys_rt_sigqueueinfo(pid_t pid, int sig, const struct siginfo_t *info);
extern void __restore_rt(void);

static int sig_valid(int sig)
{
    return sig >= 1 && sig < NSIG && !(1ULL << (sig - 1) & SIGNALS_OWN);
}

static int sig_bad(void)
{
    __errno = EINVAL;
    return -1;
}

/* Also for the signals that programs cannot use. */
int __sigaction_any(int sig, const struct sigaction *act)
{
    struct kernel_sigaction ka = {
        .sa_handler = (uint64_t)(uintptr_t)act->sa_handler,
        .sa_flags = act->sa_flags | SA_RESTORER,
        .sa_restorer = (uint64_t)(uintptr_t)__restore_rt,
        .sa_mask = act->sa_mask,
    };

    return sys_rt_sigaction(sig, &ka, NULL);
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *oact)
{
    struct kernel_sigaction ka, old;
    int rc;

    if (!sig_valid(sig))
        return sig_bad();
    if (act) {
        ka.sa_handler = (uint64_t)(uintptr_t)act->sa_handler;
        ka.sa_flags = act->sa_flags | SA_RESTORER;
        ka.sa_restorer = (uint64_t)(uintptr_t)__restore_rt;
        ka.sa_mask = act->sa_mask & ~SIGNALS_OWN;
    }
    rc = sys_rt_sigaction(sig, act ? &ka : NULL, oact ? &old : NULL);
    if (rc < 0)
        return -1;
    if (oact) {
        oact->sa_handler = (sighandler_t)(uintptr_t)old.sa_handler;
        oact->sa_flags = old.sa_flags;
        oact->sa_mask = old.sa_mask;
    }
    return 0;
}

int sigprocmask(int how, const sigset_t *set, sigset_t *oset)
{
    sigset_t mask = set ? *set & ~SIGNALS_OWN : 0;

    return sys_rt_sigprocmask(how, set ? &mask : NULL, oset);
}

int sigpending(sigset_t *set)
{
    return sys_rt_sigpending(set);
}

int sigsuspend(const sigset_t *mask)
{
    sigset_t own = *mask & ~SIGNALS_OWN;

    return sys_rt_sigsuspend(&own);
}

int sigtimedwait(const sigset_t *set, siginfo_t *info,
                 const struct timespec *timeout)
{
    return sys_rt_sigtimedwait(set, info, timeout);
}

int sigwaitinfo(const sigset_t *set, siginfo_t *info)
{
    int sig;

    do
        sig = sigtimedwait(set, info, NULL);
    while (sig < 0 && errno == EINTR);
    return sig;
}

int sigwait(const sigset_t *set, int *sig)
{
    int got = sigwaitinfo(set, NULL);

    if (got < 0)
        return errno;
    *sig = got;
    return 0;
}

int sigemptyset(sigset_t *set)
{
    *set = 0;
    return 0;
}

int sigfillset(sigset_t *set)
{
    *set = ~(sigset_t)SIGNALS_OWN;
    return 0;
}

int sigaddset(sigset_t *set, int sig)
{
    if (!sig_valid(sig))
        return sig_bad();
    *set |= (sigset_t)1 << (sig - 1);
    return 0;
}

int sigdelset(sigset_t *set, int sig)
{
    if (!sig_valid(sig))
        return sig_bad();
    *set &= ~((sigset_t)1 << (sig - 1));
    return 0;
}

int sigismember(const sigset_t *set, int sig)
{
    if (!sig_valid(sig))
        return sig_bad();
    return (int)((*set >> (sig - 1)) & 1);
}

/* BSD semantics: the handler stays installed and calls are restarted. */
sighandler_t signal(int sig, sighandler_t handler)
{
    struct sigaction act, old;

    act.sa_handler = handler;
    act.sa_flags = SA_RESTART;
    sigemptyset(&act.sa_mask);
    if (sigaction(sig, &act, &old) < 0)
        return SIG_ERR;
    return old.sa_handler;
}

int kill(pid_t pid, int sig)
{
    if (sig < 0 || sig >= NSIG)
        return sig_bad();
    return sys_kill(pid, sig);
}

int tkill(pid_t tid, int sig)
{
    if (sig < 0 || sig >= NSIG)
        return sig_bad();
    return sys_tkill(tid, sig);
}

int raise(int sig)
{
    return tkill(gettid(), sig);
}

int sigaltstack(const stack_t *ss, stack_t *oss)
{
    return sys_sigaltstack(ss, oss);
}

int sigqueue(pid_t pid, int sig, const union sigval value)
{
    struct siginfo_t info;

    memset(&info, 0, sizeof(info));
    info.si_signo = sig;
    info.si_code = SI_QUEUE;
    info.si_value = value;
    return sys_rt_sigqueueinfo(pid, sig, &info);
}

int killpg(pid_t group, int sig)
{
    if (group < 0) {
        errno = EINVAL;
        return -1;
    }
    return kill(-group, sig);
}

int siginterrupt(int sig, int ends)
{
    struct sigaction action;

    if (sigaction(sig, NULL, &action) < 0)
        return -1;
    action.sa_flags = ends ? action.sa_flags & ~(unsigned long)SA_RESTART
                           : action.sa_flags | SA_RESTART;
    return sigaction(sig, &action, NULL);
}

void psignal(int sig, const char *text)
{
    fprintf(stderr, "%s%s%s\n", text && *text ? text : "", text && *text ? ": " : "",
            strsignal(sig));
}

const char *const sys_signame[NSIG] = {
    "", "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT", "BUS", "FPE", "KILL", "USR1", "SEGV",
    "USR2", "PIPE", "ALRM", "TERM", "STKFLT", "CHLD", "CONT", "STOP", "TSTP", "TTIN", "TTOU",
    "URG", "XCPU", "XFSZ", "VTALRM", "PROF", "WINCH", "IO", "PWR", "SYS",
};
