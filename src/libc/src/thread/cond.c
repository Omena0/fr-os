/*
 * cond.c - condition variables.
 *
 * The number goes up with each signal. A thread that waits remembers it while it still has the
 * mutex, so a signal after that is not lost: the number is another one then.
 */
#include <errno.h>
#include <limits.h>
#include "thread.h"

static int wait_until(pthread_cond_t *condition, pthread_mutex_t *mutex, clockid_t clock,
                      const struct timespec *until)
{
    uint32_t sequence = __atomic_load_n(&condition->sequence, __ATOMIC_ACQUIRE);
    int err, lock_err;

    if (until && !is_time(until))
        return EINVAL;
    err = pthread_mutex_unlock(mutex);
    if (err)
        return err;
    err = __futex_wait_cancel(&condition->sequence, sequence, clock, until);
    /* The handlers for a cancelled thread expect that it has the mutex. */
    lock_err = pthread_mutex_lock(mutex);
    if (err == THREAD_CANCELLED)
        __cancel();
    if (lock_err)
        return lock_err;
    return err == ETIMEDOUT ? err : 0;
}

int pthread_cond_wait(pthread_cond_t *condition, pthread_mutex_t *mutex)
{
    return wait_until(condition, mutex, CLOCK_MONOTONIC, NULL);
}

int pthread_cond_timedwait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                           const struct timespec *until)
{
    return wait_until(condition, mutex, condition->clock, until);
}

int pthread_cond_clockwait(pthread_cond_t *condition, pthread_mutex_t *mutex, clockid_t clock,
                           const struct timespec *until)
{
    return is_wait_clock(clock) ? wait_until(condition, mutex, clock, until) : EINVAL;
}

static int wake(pthread_cond_t *condition, int count)
{
    __atomic_add_fetch(&condition->sequence, 1, __ATOMIC_ACQ_REL);
    __futex_wake(&condition->sequence, count);
    return 0;
}

int pthread_cond_signal(pthread_cond_t *condition)
{
    return wake(condition, 1);
}

int pthread_cond_broadcast(pthread_cond_t *condition)
{
    return wake(condition, INT_MAX);
}

int pthread_cond_init(pthread_cond_t *condition, const pthread_condattr_t *attr)
{
    *condition = (pthread_cond_t){ .clock = attr ? attr->clock : CLOCK_REALTIME };
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *condition)
{
    (void)condition;
    return 0;
}

int pthread_condattr_init(pthread_condattr_t *attr)
{
    *attr = (pthread_condattr_t){ .clock = CLOCK_REALTIME };
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock)
{
    if (!is_wait_clock(clock))
        return EINVAL;
    attr->clock = clock;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t *attr, clockid_t *clock)
{
    *clock = attr->clock;
    return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t *attr, int shared)
{
    if (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)
        return EINVAL;
    attr->shared = shared;
    return 0;
}

int pthread_condattr_getpshared(const pthread_condattr_t *attr, int *shared)
{
    *shared = attr->shared;
    return 0;
}
