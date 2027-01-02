/*
 * lock.c - the locks inside of the library. See thread_impl.h.
 */
#include <errno.h>
#include <uapi/syscall.h>
#include "thread_impl.h"

extern long __syscall3(long number, long a, long b, long c);
extern long __syscall4(long number, long a, long b, long c, long d);

bool __threads_exist;
__thread unsigned __locks_held;

bool __lock_try(struct lock *lock)
{
    uint32_t nobody = 0;

    if (__atomic_load_n(&lock->owner, __ATOMIC_RELAXED) != &errno) {
        if (!__atomic_compare_exchange_n(&lock->state, &nobody, 1, false, __ATOMIC_ACQUIRE,
                                         __ATOMIC_RELAXED))
            return false;
        __atomic_store_n(&lock->owner, &errno, __ATOMIC_RELAXED);
    }
    lock->depth++;
    __locks_held++;
    return true;
}

void __lock_take(struct lock *lock)
{
    if (__lock_try(lock))
        return;
    while (__atomic_exchange_n(&lock->state, 2, __ATOMIC_ACQUIRE))
        __syscall4(SYS_futex, (long)&lock->state, FUTEX_WAIT_PRIVATE, 2, 0);
    __atomic_store_n(&lock->owner, &errno, __ATOMIC_RELAXED);
    lock->depth = 1;
    __locks_held++;
}

void __lock_drop(struct lock *lock)
{
    __locks_held--;
    if (--lock->depth)
        return;
    __atomic_store_n(&lock->owner, NULL, __ATOMIC_RELAXED);
    if (__atomic_exchange_n(&lock->state, 0, __ATOMIC_RELEASE) == 2)
        __syscall3(SYS_futex, (long)&lock->state, FUTEX_WAKE_PRIVATE, 1);
}
