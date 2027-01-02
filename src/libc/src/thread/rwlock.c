/*
 * rwlock.c - locks that many threads can have for reading, or one for writing.
 *
 * The state is the number of readers, or WRITER, and WAITERS if somebody may sleep. A thread
 * that only wants to read does not wait for one that waits to write, as it may have the lock
 * already.
 */
#include <errno.h>
#include <limits.h>
#include "thread.h"

#define WAITERS 0x80000000u
#define WRITER  0x7FFFFFFFu

/* `clock` is -1 to try it only once. */
static int lock(pthread_rwlock_t *l, bool write, clockid_t clock, const struct timespec *until)
{
    for (;;) {
        uint32_t state = __atomic_load_n(&l->state, __ATOMIC_RELAXED), users = state & WRITER;
        int err;

        if (write ? !users : users < WRITER - 1) {
            if (!__atomic_compare_exchange_n(&l->state, &state,
                                             write ? state | WRITER : state + 1, false,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                continue;
            if (write)
                l->writer = this_thread()->tid;
            return 0;
        }
        if (clock < 0)
            return EBUSY;
        if (users == WRITER && l->writer == this_thread()->tid)
            return EDEADLK;
        if (!write && users == WRITER - 1)
            return EAGAIN;
        if (until && !is_time(until))
            return EINVAL;
        if (!(state & WAITERS) &&
            !__atomic_compare_exchange_n(&l->state, &state, state | WAITERS, false,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            continue;
        err = __futex_wait(&l->state, state | WAITERS, clock, until);
        if (err == ETIMEDOUT)
            return err;
    }
}

int pthread_rwlock_unlock(pthread_rwlock_t *l)
{
    uint32_t state = __atomic_load_n(&l->state, __ATOMIC_RELAXED), next;

    if ((state & WRITER) == WRITER)
        l->writer = 0;
    do {
        uint32_t users = state & WRITER;

        if (!users)
            return EPERM;
        next = users == WRITER || users == 1 ? 0 : state - 1;
    } while (!__atomic_compare_exchange_n(&l->state, &state, next, false, __ATOMIC_RELEASE,
                                          __ATOMIC_RELAXED));
    /* All of them, as they may all want to read. Who has to wait again says so again. */
    if (!next && state & WAITERS)
        __futex_wake(&l->state, INT_MAX);
    return 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l)
{
    return lock(l, false, CLOCK_MONOTONIC, NULL);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *l)
{
    return lock(l, false, -1, NULL);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t *l, const struct timespec *until)
{
    return lock(l, false, CLOCK_REALTIME, until);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *l)
{
    return lock(l, true, CLOCK_MONOTONIC, NULL);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *l)
{
    return lock(l, true, -1, NULL);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t *l, const struct timespec *until)
{
    return lock(l, true, CLOCK_REALTIME, until);
}

int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *attr)
{
    (void)attr;
    *l = (pthread_rwlock_t)PTHREAD_RWLOCK_INITIALIZER;
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *l)
{
    return l->state & WRITER ? EBUSY : 0;
}

int pthread_rwlockattr_init(pthread_rwlockattr_t *attr)
{
    attr->shared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_rwlockattr_setpshared(pthread_rwlockattr_t *attr, int shared)
{
    if (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)
        return EINVAL;
    attr->shared = shared;
    return 0;
}

int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t *attr, int *shared)
{
    *shared = attr->shared;
    return 0;
}
