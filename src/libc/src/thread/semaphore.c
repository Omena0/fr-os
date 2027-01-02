/*
 * semaphore.c - counters that can be waited for.
 *
 * The value and the number of threads that wait are in one word of 64 bits, so that
 * sem_post() knows in one step whether to wake somebody. After that the semaphore may be gone.
 */
#include <errno.h>
#include <semaphore.h>
#include "thread.h"

#define ONE_WAITER (1ULL << 32)

static int fail(int err)
{
    errno = err;
    return -1;
}

/* The low half, for the kernel. */
static volatile uint32_t *value_word(sem_t *sem)
{
    return (volatile uint32_t *)&sem->state;
}

int sem_init(sem_t *sem, int shared, unsigned value)
{
    (void)shared;
    if (value > SEM_VALUE_MAX)
        return fail(EINVAL);
    sem->state = value;
    return 0;
}

int sem_destroy(sem_t *sem)
{
    (void)sem;
    return 0;
}

int sem_getvalue(sem_t *sem, int *value)
{
    *value = (int)__atomic_load_n(value_word(sem), __ATOMIC_RELAXED);
    return 0;
}

int sem_post(sem_t *sem)
{
    uint64_t state = __atomic_load_n(&sem->state, __ATOMIC_RELAXED);

    do {
        if ((uint32_t)state == SEM_VALUE_MAX)
            return fail(EOVERFLOW);
    } while (!__atomic_compare_exchange_n(&sem->state, &state, state + 1, false,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    if (state >= ONE_WAITER)
        __futex_wake(value_word(sem), 1);
    return 0;
}

/* Take one, and with `minus` also something else off the state. */
static bool take(sem_t *sem, uint64_t minus)
{
    uint64_t state = __atomic_load_n(&sem->state, __ATOMIC_RELAXED);

    while ((uint32_t)state)
        if (__atomic_compare_exchange_n(&sem->state, &state, state - 1 - minus, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return true;
    return false;
}

int sem_trywait(sem_t *sem)
{
    return take(sem, 0) ? 0 : fail(EAGAIN);
}

static int wait_until(sem_t *sem, clockid_t clock, const struct timespec *until)
{
    int err;

    pthread_testcancel();
    if (take(sem, 0))
        return 0;
    if (until && !is_time(until))
        return fail(EINVAL);
    __atomic_add_fetch(&sem->state, ONE_WAITER, __ATOMIC_SEQ_CST);
    while (!take(sem, ONE_WAITER)) {
        err = __futex_wait_cancel(value_word(sem), 0, clock, until);
        if (err != THREAD_CANCELLED && err != ETIMEDOUT && err != EINTR)
            continue;
        __atomic_sub_fetch(&sem->state, ONE_WAITER, __ATOMIC_SEQ_CST);
        if (err == THREAD_CANCELLED)
            __cancel();
        return fail(err);
    }
    return 0;
}

int sem_wait(sem_t *sem)
{
    return wait_until(sem, CLOCK_MONOTONIC, NULL);
}

int sem_timedwait(sem_t *sem, const struct timespec *until)
{
    return wait_until(sem, CLOCK_REALTIME, until);
}

int sem_clockwait(sem_t *sem, clockid_t clock, const struct timespec *until)
{
    return is_wait_clock(clock) ? wait_until(sem, clock, until) : fail(EINVAL);
}
