/*
 * signal.h - signal dispositions and the signal mask.
 *
 * SIG_DFL and SIG_IGN are typed here as function pointers, as C programs
 * expect. The kernel stores them as the plain values SIGACT_DFL and SIGACT_IGN,
 * and sigaction() converts.
 */
#ifndef SIGNAL_H
#define SIGNAL_H

#include <uapi/signal.h>
#include <uapi/ucontext.h>
#include <uapi/syscall.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The first two real-time signals are for the library, such as pthread_cancel(). */
#undef SIGRTMIN
#define SIGRTMIN 34

typedef void (*sighandler_t)(int);

#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

/* The standard name; the kernel ABI only has the struct tag. */
typedef struct siginfo_t siginfo_t;
typedef int sig_atomic_t;

struct sigaction {
    union {
        sighandler_t sa_handler;
        void (*sa_sigaction)(int, struct siginfo_t *, void *); /* SA_SIGINFO */
    };
    unsigned long sa_flags;
    sigset_t sa_mask;
};

int sigaction(int sig, const struct sigaction *act, struct sigaction *oact);
int sigprocmask(int how, const sigset_t *set, sigset_t *oset);
int sigpending(sigset_t *set);
int sigsuspend(const sigset_t *mask);

/* Take a signal of `set` that is pending, or wait for one. The program blocks them
 * first. sigwait() returns an error number, the others -1 and errno. */
int sigwait(const sigset_t *set, int *sig);
int sigwaitinfo(const sigset_t *set, siginfo_t *info);
int sigtimedwait(const sigset_t *set, siginfo_t *info,
                 const struct timespec *timeout);
/* Whether a system call that the signal interrupts ends, or starts again. */
int siginterrupt(int sig, int ends);

/* Print what the signal is called, after `text` if it is not empty. */
void psignal(int sig, const char *text);
extern const char *const sys_signame[];     /* "HUP" and so on, up to NSIG */

int sigemptyset(sigset_t *set);
int sigfillset(sigset_t *set);
int sigaddset(sigset_t *set, int sig);
int sigdelset(sigset_t *set, int sig);
int sigismember(const sigset_t *set, int sig);
sighandler_t signal(int sig, sighandler_t handler);
int kill(pid_t pid, int sig);
int killpg(pid_t group, int sig);
int tkill(pid_t tid, int sig);
int raise(int sig);
int sigaltstack(const stack_t *ss, stack_t *oss);

/* Send a queued real-time signal carrying a value (sigqueue(2)). */
int sigqueue(pid_t pid, int sig, const union sigval value);

#ifdef __cplusplus
}
#endif

#endif /* SIGNAL_H */
