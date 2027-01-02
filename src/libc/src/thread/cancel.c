/*
 * cancel.c - ending another thread, at a point where it agrees to that.
 *
 * pthread_cancel() sets a flag and sends a signal. The system calls that can wait look at the
 * flag first (cancel_point.S), and the signal is for a thread that is in such a call already.
 *
 * A thread that holds a lock of the library, for example of a FILE, is not cancelled, or
 * nobody else could take that lock again. So the functions of stdio.h are not such points
 * once there are threads.
 */
#include <errno.h>
#include <string.h>
#include "thread.h"

extern long __cancel_point(volatile uint32_t *cancelled, long number, long a, long b, long c,
                           long d, long e, long f);
extern const char __cancel_point_begin[], __cancel_point_end[], __cancel_point_cancel[];

bool __cancel_due(const struct thread *t)
{
    return t->cancelled && !t->cancel_disabled && !__locks_held;
}

long __syscall_point_raw(long number, long a, long b, long c, long d, long e, long f)
{
    struct thread *t;
    long rc;

    if (!__threads_exist)
        return __syscall6(number, a, b, c, d, e, f);
    t = this_thread();
    if (t->cancel_disabled || __locks_held)
        return __syscall6(number, a, b, c, d, e, f);
    rc = __cancel_point(&t->cancelled, number, a, b, c, d, e, f);
    /* Some calls do not start again after a signal, and have done nothing then. */
    return rc == -EINTR && t->cancelled ? -ECANCELED : rc;
}

long __syscall_point(long number, long a, long b, long c, long d, long e, long f)
{
    long rc = __syscall_point_raw(number, a, b, c, d, e, f);

    if (rc == -ECANCELED)
        __cancel();
    return rc;
}

static void on_signal(int sig, siginfo_t *info, void *context)
{
    greg_t *rip = &((ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
    struct thread *t = this_thread();

    (void)sig;
    (void)info;
    if (!__cancel_due(t))
        return;
    if (*rip >= (greg_t)__cancel_point_begin && *rip < (greg_t)__cancel_point_end) {
        *rip = (greg_t)__cancel_point_cancel;
    } else if (t->cancel_anywhere) {
        const sigset_t own = 1ULL << (SIGNAL_CANCEL - 1);

        /* This never returns from the handler. */
        __syscall3(SYS_rt_sigprocmask, SIG_UNBLOCK, (long)&own, 0);
        __cancel();
    }
}

static void prepare(void)
{
    struct sigaction action = { .sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_RESTART };

    __sigaction_any(SIGNAL_CANCEL, &action);
    /* From now on, system calls look at the flag, also if this is the only thread. */
    __threads_exist = true;
}

int pthread_cancel(pthread_t thread)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    struct thread *t = (struct thread *)thread;

    pthread_once(&once, prepare);
    if (__atomic_exchange_n(&t->cancelled, 1, __ATOMIC_ACQ_REL))
        return 0;
    if (t == this_thread()) {
        if (t->cancel_anywhere && __cancel_due(t))
            __cancel();
        return 0;
    }
    return pthread_kill(thread, SIGNAL_CANCEL);
}

void pthread_testcancel(void)
{
    if (__threads_exist && __cancel_due(this_thread()))
        __cancel();
}

int pthread_setcancelstate(int state, int *old)
{
    struct thread *t = this_thread();

    if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE)
        return EINVAL;
    if (old)
        *old = t->cancel_disabled ? PTHREAD_CANCEL_DISABLE : PTHREAD_CANCEL_ENABLE;
    t->cancel_disabled = state == PTHREAD_CANCEL_DISABLE;
    if (t->cancel_anywhere)
        pthread_testcancel();
    return 0;
}

int pthread_setcanceltype(int type, int *old)
{
    struct thread *t = this_thread();

    if (type != PTHREAD_CANCEL_DEFERRED && type != PTHREAD_CANCEL_ASYNCHRONOUS)
        return EINVAL;
    if (old)
        *old = t->cancel_anywhere ? PTHREAD_CANCEL_ASYNCHRONOUS : PTHREAD_CANCEL_DEFERRED;
    t->cancel_anywhere = type == PTHREAD_CANCEL_ASYNCHRONOUS;
    if (t->cancel_anywhere)
        pthread_testcancel();
    return 0;
}

void __thread_cleanup_push(struct __thread_cleanup *c)
{
    struct thread *t = this_thread();

    c->next = t->cleanup;
    t->cleanup = c;
}

void __thread_cleanup_pop(struct __thread_cleanup *c, int run)
{
    this_thread()->cleanup = c->next;
    if (run)
        c->function(c->argument);
}
