/*
 * waitqueue.h - waiting for something to happen to an object.
 *
 * An object that tasks can wait for (a pipe, the terminal, an epoll instance) has a
 * struct wait_queue, and calls wait_queue_wake() whenever its state may have
 * changed. An entry says what to do then. For a waiting task that is to wake it; an
 * epoll instance only notes which descriptor to look at.
 *
 * A wakeup is a hint. The waiter always looks at the object again, so waking too
 * often costs time and nothing else.
 */
#ifndef WAITQUEUE_H
#define WAITQUEUE_H

#include <types.h>
#include <list.h>
#include <spinlock.h>

struct file;
struct task;
struct wait_entry;

/* Called with the queue's lock held and interrupts off, maybe from an interrupt
 * handler. It must not add to or remove from the same queue. */
typedef void (*wait_wake_fn)(struct wait_entry *entry);

struct wait_queue {
    spinlock_t lock;
    struct list_head entries;
};

struct wait_entry {
    struct list_head node;
    struct wait_queue *queue;       /* NULL while it is on none */
    wait_wake_fn wake;
};

#define WAIT_QUEUE_INIT(name) { SPINLOCK_INIT, { &(name).entries, &(name).entries } }

void wait_queue_init(struct wait_queue *q);
void wait_queue_add(struct wait_queue *q, struct wait_entry *entry,
                    wait_wake_fn wake);

/* When this returns, entry->wake is not running and will not run again. Does
 * nothing for an entry that is on no queue. */
void wait_queue_remove(struct wait_entry *entry);

/* Usable under any lock that is not taken by a wake function, and from interrupt
 * handlers. */
void wait_queue_wake(struct wait_queue *q);

/* ------------------------------------------------------- a waiting task ----- */

/* The current task while it waits on any number of queues. */
struct waiter {
    struct task *task;
    bool woken;
};

struct waiter_entry {
    struct wait_entry entry;
    struct waiter *waiter;
};

#define WAIT_FOREVER (~0ULL)

void waiter_init(struct waiter *w);
void waiter_add(struct waiter *w, struct waiter_entry *e, struct wait_queue *q);

/*
 * The pattern is: waiter_reset(), look at the objects, and if there is nothing to
 * do, waiter_sleep(). A wakeup after the reset is not lost, however early it comes.
 *
 * waiter_sleep() returns after a wakeup, when a signal needs attention, at
 * `deadline` (ktime_mono_ns(), or WAIT_FOREVER), or for no reason at all.
 */
void waiter_reset(struct waiter *w);
void waiter_sleep(struct waiter *w, u64 deadline);

/* Wake the task of a waiter whose `woken` is set. For queues of another kind; what is on a
 * struct wait_queue is woken with that. Call sched_preempt_if_outranked() without locks
 * afterwards. */
void waiter_notify(struct task *task);

/*
 * Read or write a file that may have to wait. `attempt` does the work or returns
 * -EAGAIN, and is repeated whenever `q` is woken. With O_NONBLOCK there is one
 * attempt. Returns -ERESTARTSYS if a signal ends the wait.
 */
typedef ssize_t (*file_attempt_fn)(struct file *f, void *buf, size_t count);
ssize_t file_wait_io(struct file *f, struct wait_queue *q,
                     file_attempt_fn attempt, void *buf, size_t count);

#endif /* WAITQUEUE_H */
