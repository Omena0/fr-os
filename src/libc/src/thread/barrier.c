/*
 * barrier.c - barriers, where a number of threads wait for each other, and spinlocks.
 */
#include <errno.h>
#include "thread.h"

int pthread_barrier_init(pthread_barrier_t *b, const pthread_barrierattr_t *attr, unsigned count)
{
    (void)attr;
    if (!count)
        return EINVAL;
    *b = (pthread_barrier_t){ .lock = PTHREAD_MUTEX_INITIALIZER,
                              .changed = PTHREAD_COND_INITIALIZER, .count = count };
    return 0;
}

int pthread_barrier_wait(pthread_barrier_t *b)
{
    int old, rc = 0;
    unsigned round;

    /* This is not a place where a thread can be cancelled. */
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    pthread_mutex_lock(&b->lock);
    b->inside++;
    round = b->round;
    if (++b->arrived == b->count) {
        b->arrived = 0;
        b->round++;
        pthread_cond_broadcast(&b->changed);
        rc = PTHREAD_BARRIER_SERIAL_THREAD;
    }
    while (round == b->round)
        pthread_cond_wait(&b->changed, &b->lock);
    if (!--b->inside)
        pthread_cond_broadcast(&b->changed);
    pthread_mutex_unlock(&b->lock);
    pthread_setcancelstate(old, NULL);
    return rc;
}

/* One thread may do this as soon as it has passed, when others are still on their way out. */
int pthread_barrier_destroy(pthread_barrier_t *b)
{
    int old, rc = 0;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    pthread_mutex_lock(&b->lock);
    if (b->arrived)
        rc = EBUSY;
    while (!rc && b->inside)
        pthread_cond_wait(&b->changed, &b->lock);
    pthread_mutex_unlock(&b->lock);
    pthread_setcancelstate(old, NULL);
    return rc;
}

int pthread_barrierattr_init(pthread_barrierattr_t *attr)
{
    attr->shared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_barrierattr_destroy(pthread_barrierattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_barrierattr_setpshared(pthread_barrierattr_t *attr, int shared)
{
    return pthread_rwlockattr_setpshared(attr, shared);
}

int pthread_barrierattr_getpshared(const pthread_barrierattr_t *attr, int *shared)
{
    return pthread_rwlockattr_getpshared(attr, shared);
}

/* ------------------------------------------------------------------- spinlocks ----- */

int pthread_spin_init(pthread_spinlock_t *lock, int shared)
{
    (void)shared;
    *lock = 0;
    return 0;
}

int pthread_spin_destroy(pthread_spinlock_t *lock)
{
    (void)lock;
    return 0;
}

int pthread_spin_trylock(pthread_spinlock_t *lock)
{
    return __atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE) ? EBUSY : 0;
}

int pthread_spin_lock(pthread_spinlock_t *lock)
{
    /* Who has the lock may need this processor to get on. */
    for (unsigned n = 1; pthread_spin_trylock(lock); n++) {
        if (n % 100)
            __builtin_ia32_pause();
        else
            sched_yield();
    }
    return 0;
}

int pthread_spin_unlock(pthread_spinlock_t *lock)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
    return 0;
}
