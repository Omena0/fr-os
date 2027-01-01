/*
 * mutex.c - a lock whose holder may sleep.
 */
#include <mutex.h>
#include <panic.h>
#include <percpu.h>
#include <sched.h>
#include <signals.h>
#include <task.h>

static bool try_lock(struct mutex *m)
{
    bool free = false;

    if (!__atomic_compare_exchange_n(&m->locked, &free, true, false, __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED))
        return false;
    m->owner = current_task();
    return true;
}

bool mutex_held(const struct mutex *m)
{
    return m->locked && m->owner == current_task();
}

void mutex_lock(struct mutex *m)
{
    struct waiter waiter;
    struct waiter_entry entry;

    if (try_lock(m))
        return;
    if (mutex_held(m))
        panic("mutex %p: taken twice by the same task", (void *)m);
    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &m->waiters);
    for (;;) {
        waiter_reset(&waiter);
        if (try_lock(m))
            break;
        /* A pending signal makes the sleep return at once. Let the holder run. */
        if (signal_pending())
            sched_yield();
        else
            waiter_sleep(&waiter, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
}

void mutex_unlock(struct mutex *m)
{
    m->owner = NULL;
    __atomic_store_n(&m->locked, false, __ATOMIC_RELEASE);
    wait_queue_wake(&m->waiters);
}
