/*
 * mutex.c - locks that one thread has at a time.
 *
 * The word is 0, or the id of the thread that has the lock. FUTEX_WAITERS is set in it when
 * somebody may sleep until it is free, so that only then a system call is necessary.
 *
 * A robust mutex is on a list while a thread has it. When the thread ends, or the kernel finds
 * the list after the process is gone, the word becomes FUTEX_OWNER_DIED, and the next owner
 * hears that what the lock protects may be in a bad state.
 */
#include <errno.h>
#include <limits.h>
#include "thread.h"

#define KIND_TYPE   3u
#define KIND_ROBUST 4u
#define KIND_SHARED 8u          /* makes no difference */

/* The word of a robust one that nobody has repaired. It is no thread. */
#define BROKEN FUTEX_TID_MASK

#define MUTEX_OF(entry) ((pthread_mutex_t *)((char *)(entry) - offsetof(pthread_mutex_t, link)))

/* ------------------------------------------------------- the list of robust ones ----- */

static struct robust_list *link_of(pthread_mutex_t *mutex)
{
    return (struct robust_list *)&mutex->link;
}

/* While a thread takes or drops a robust mutex, the kernel has to know which. */
static void robust_begin(struct thread *t, pthread_mutex_t *mutex)
{
    if (!t->robust_known) {
        t->robust.futex_offset = (long)offsetof(pthread_mutex_t, word) -
                                 (long)offsetof(pthread_mutex_t, link);
        __syscall2(SYS_set_robust_list, (long)&t->robust, sizeof(t->robust));
        t->robust_known = true;
    }
    t->robust.list_op_pending = link_of(mutex);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
}

static void robust_end(struct thread *t)
{
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    t->robust.list_op_pending = NULL;
}

static void robust_add(struct thread *t, pthread_mutex_t *mutex)
{
    link_of(mutex)->next = t->robust.list.next;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    t->robust.list.next = link_of(mutex);
}

static void robust_remove(struct thread *t, pthread_mutex_t *mutex)
{
    struct robust_list *at = &t->robust.list;

    while (at->next != link_of(mutex) && at->next != &t->robust.list)
        at = at->next;
    if (at->next == link_of(mutex))
        at->next = link_of(mutex)->next;
}

/* The thread ends. The kernel would do the same, but the list may be gone by then. */
void __mutex_release_robust(struct thread *t)
{
    while (t->robust.list.next != &t->robust.list) {
        pthread_mutex_t *mutex = MUTEX_OF(t->robust.list.next);

        robust_begin(t, mutex);
        t->robust.list.next = t->robust.list.next->next;
        if (__atomic_exchange_n(&mutex->word, FUTEX_OWNER_DIED, __ATOMIC_RELEASE) & FUTEX_WAITERS)
            __futex_wake(&mutex->word, 1);
        robust_end(t);
    }
}

/* ------------------------------------------------------------ taking and dropping ----- */

/* `clock` is -1 to try it only once. */
static int take(struct thread *t, pthread_mutex_t *mutex, clockid_t clock,
                const struct timespec *until)
{
    uint32_t waiters = 0;

    for (;;) {
        uint32_t word = __atomic_load_n(&mutex->word, __ATOMIC_RELAXED);
        int err;

        if (!(word & FUTEX_TID_MASK)) {
            if (!__atomic_compare_exchange_n(&mutex->word, &word,
                                             t->tid | (word & FUTEX_WAITERS) | waiters, false,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                continue;
            if (word & FUTEX_OWNER_DIED)
                mutex->damaged = 1;
            return word & FUTEX_OWNER_DIED ? EOWNERDEAD : 0;
        }
        if (mutex->kind & KIND_ROBUST && (word & FUTEX_TID_MASK) == BROKEN)
            return ENOTRECOVERABLE;
        if (clock < 0)
            return EBUSY;
        if (until && !is_time(until))
            return EINVAL;
        if (!(word & FUTEX_WAITERS) &&
            !__atomic_compare_exchange_n(&mutex->word, &word, word | FUTEX_WAITERS, false,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            continue;
        err = __futex_wait(&mutex->word, word | FUTEX_WAITERS, clock, until);
        if (err == ETIMEDOUT)
            return err;
        /* Others may still sleep, and this thread does not know. */
        waiters = FUTEX_WAITERS;
    }
}

static int lock(pthread_mutex_t *mutex, clockid_t clock, const struct timespec *until)
{
    struct thread *t = this_thread();
    uint32_t type = mutex->kind & KIND_TYPE, nobody = 0;
    int err;

    if (!mutex->kind && __atomic_compare_exchange_n(&mutex->word, &nobody, t->tid, false,
                                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
    if (type != PTHREAD_MUTEX_NORMAL &&
        (__atomic_load_n(&mutex->word, __ATOMIC_RELAXED) & FUTEX_TID_MASK) == t->tid) {
        if (type == PTHREAD_MUTEX_ERRORCHECK)
            return clock < 0 ? EBUSY : EDEADLK;
        if (mutex->depth == UINT32_MAX)
            return EAGAIN;
        mutex->depth++;
        return 0;
    }
    if (!(mutex->kind & KIND_ROBUST))
        return take(t, mutex, clock, until);

    robust_begin(t, mutex);
    err = take(t, mutex, clock, until);
    if (!err || err == EOWNERDEAD)
        robust_add(t, mutex);
    if (err == EOWNERDEAD)
        mutex->depth = 0;
    robust_end(t);
    return err;
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    return lock(mutex, CLOCK_MONOTONIC, NULL);
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    return lock(mutex, -1, NULL);
}

int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock,
                            const struct timespec *until)
{
    return is_wait_clock(clock) ? lock(mutex, clock, until) : EINVAL;
}

int pthread_mutex_timedlock(pthread_mutex_t *mutex, const struct timespec *until)
{
    return lock(mutex, CLOCK_REALTIME, until);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    bool robust = mutex->kind & KIND_ROBUST;
    struct thread *t = NULL;
    uint32_t old, next = 0;

    /* Any thread can unlock a normal one. That is wrong, but programs do it. */
    if (mutex->kind & (KIND_TYPE | KIND_ROBUST)) {
        t = this_thread();
        if ((__atomic_load_n(&mutex->word, __ATOMIC_RELAXED) & FUTEX_TID_MASK) != t->tid)
            return EPERM;
        if (mutex->depth) {
            mutex->depth--;
            return 0;
        }
    }
    if (robust) {
        robust_begin(t, mutex);
        robust_remove(t, mutex);
        if (mutex->damaged)
            next = BROKEN;
    }
    old = __atomic_exchange_n(&mutex->word, next, __ATOMIC_RELEASE);
    if (old & FUTEX_WAITERS)
        __futex_wake(&mutex->word, next ? INT_MAX : 1);
    if (robust)
        robust_end(t);
    return old ? 0 : EPERM;
}

int pthread_mutex_consistent(pthread_mutex_t *mutex)
{
    if (!(mutex->kind & KIND_ROBUST) || !mutex->damaged ||
        (mutex->word & FUTEX_TID_MASK) != this_thread()->tid)
        return EINVAL;
    mutex->damaged = 0;
    return 0;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr)
{
    *mutex = (pthread_mutex_t){ .kind = attr ? attr->kind : PTHREAD_MUTEX_DEFAULT };
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    uint32_t word = __atomic_load_n(&mutex->word, __ATOMIC_ACQUIRE) & FUTEX_TID_MASK;

    return word && word != BROKEN ? EBUSY : 0;
}

/* ------------------------------------------------------------------- attributes ----- */

int pthread_mutexattr_init(pthread_mutexattr_t *attr)
{
    attr->kind = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type)
{
    if (type < PTHREAD_MUTEX_NORMAL || type > PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    attr->kind = (attr->kind & ~KIND_TYPE) | (uint32_t)type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type)
{
    *type = (int)(attr->kind & KIND_TYPE);
    return 0;
}

static int set_flag(pthread_mutexattr_t *attr, uint32_t flag, int on)
{
    if (on != 0 && on != 1)
        return EINVAL;
    attr->kind = on ? attr->kind | flag : attr->kind & ~flag;
    return 0;
}

int pthread_mutexattr_setrobust(pthread_mutexattr_t *attr, int robust)
{
    return set_flag(attr, KIND_ROBUST, robust);
}

int pthread_mutexattr_getrobust(const pthread_mutexattr_t *attr, int *robust)
{
    *robust = attr->kind & KIND_ROBUST ? PTHREAD_MUTEX_ROBUST : PTHREAD_MUTEX_STALLED;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t *attr, int shared)
{
    return set_flag(attr, KIND_SHARED, shared);
}

int pthread_mutexattr_getpshared(const pthread_mutexattr_t *attr, int *shared)
{
    *shared = attr->kind & KIND_SHARED ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_mutexattr_setprotocol(pthread_mutexattr_t *attr, int protocol)
{
    (void)attr;
    return protocol == PTHREAD_PRIO_NONE ? 0 :
           protocol == PTHREAD_PRIO_INHERIT || protocol == PTHREAD_PRIO_PROTECT ? ENOTSUP
                                                                                : EINVAL;
}

int pthread_mutexattr_getprotocol(const pthread_mutexattr_t *attr, int *protocol)
{
    (void)attr;
    *protocol = PTHREAD_PRIO_NONE;
    return 0;
}
