/*
 * clone.c - new processes that share more or less with this one, and descriptors for processes.
 */
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/pidfd.h>
#include <uapi/syscall.h>

_Static_assert(SYS_exit == 2 && SYS_clone == 8 && EINVAL == 22 &&
               (CLONE_VFORK | CLONE_VM | SIGCHLD) == 0x4111, "clone.S has these numbers");

extern long __syscall2(long number, long a, long b);
extern long __syscall3(long number, long a, long b, long c);
extern long __syscall4(long number, long a, long b, long c, long d);
extern int __clone(int (*function)(void *), void *stack, int flags, void *argument,
                   pid_t *parent_tid, void *tls, pid_t *child_tid);

int __clone_failed(long error)
{
    errno = (int)-error;
    return -1;
}

static int result(long value)
{
    return value < 0 ? __clone_failed(value) : (int)value;
}

int clone(int (*function)(void *), void *stack, int flags, void *argument, ...)
{
    pid_t *parent_tid, *child_tid;
    va_list more;
    void *tls;

    /* Those that the flags do not ask for may be missing. Reading them does no harm. */
    va_start(more, argument);
    parent_tid = va_arg(more, pid_t *);
    tls = va_arg(more, void *);
    child_tid = va_arg(more, pid_t *);
    va_end(more);
    return __clone(function, stack, flags, argument, parent_tid, tls, child_tid);
}

int pidfd_open(pid_t pid, unsigned int flags)
{
    return result(__syscall2(SYS_pidfd_open, pid, flags));
}

int pidfd_send_signal(int pidfd, int sig, siginfo_t *info, unsigned int flags)
{
    return result(__syscall4(SYS_pidfd_send_signal, pidfd, sig, (long)info, flags));
}

int pidfd_getfd(int pidfd, int fd, unsigned int flags)
{
    return result(__syscall3(SYS_pidfd_getfd, pidfd, fd, flags));
}
