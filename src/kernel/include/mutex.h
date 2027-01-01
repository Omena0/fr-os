/*
 * mutex.h - a lock whose holder may sleep.
 *
 * Not for interrupt handlers, and not under a spinlock. The task that has it must not
 * take it again. mutex_lock() cannot be interrupted by a signal, so what it protects
 * must come to an end by itself.
 */
#ifndef MUTEX_H
#define MUTEX_H

#include <types.h>
#include <waitqueue.h>

struct task;

struct mutex {
    struct task *owner;             /* NULL if it is free */
    bool locked;                    /* `owner` is NULL during the boot */
    struct wait_queue waiters;
};

#define MUTEX_INIT(name) { NULL, false, WAIT_QUEUE_INIT((name).waiters) }

void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);
bool mutex_held(const struct mutex *m);     /* by the current task */

#endif /* MUTEX_H */
