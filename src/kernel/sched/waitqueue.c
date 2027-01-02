/*
 * waitqueue.c - waiting for something to happen to an object. See waitqueue.h.
 */
#include <export.h>
#include <waitqueue.h>
#include <io.h>
#include <ktime.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <task.h>
#include <uapi/errno.h>

void wait_queue_init(struct wait_queue *q)
{
    spinlock_init(&q->lock);
    list_init(&q->entries);
}
EXPORT_SYMBOL(wait_queue_init);

void wait_queue_add(struct wait_queue *q, struct wait_entry *entry,
                    wait_wake_fn wake)
{
    u64 flags = spinlock_irqsave(&q->lock);

    entry->queue = q;
    entry->wake = wake;
    list_add_tail(&entry->node, &q->entries);
    spinlock_unlock_irqrestore(&q->lock, flags);
}

void wait_queue_remove(struct wait_entry *entry)
{
    struct wait_queue *q = entry->queue;
    u64 flags;

    if (!q)
        return;
    flags = spinlock_irqsave(&q->lock);
    list_del_init(&entry->node);
    entry->queue = NULL;
    spinlock_unlock_irqrestore(&q->lock, flags);
}
EXPORT_SYMBOL(wait_queue_remove);

void wait_queue_wake(struct wait_queue *q)
{
    struct wait_entry *entry;
    u64 flags = spinlock_irqsave(&q->lock);
    bool any = !list_empty(&q->entries);

    list_for_each_entry(entry, &q->entries, node)
        entry->wake(entry);
    spinlock_unlock_irqrestore(&q->lock, flags);

    /* The wake functions could not switch tasks under the lock. */
    if (any)
        sched_preempt_if_outranked();
}
EXPORT_SYMBOL(wait_queue_wake);

/* ------------------------------------------------------- a waiting task ----- */

void waiter_init(struct waiter *w)
{
    w->task = current_task();
    w->woken = false;
}
EXPORT_SYMBOL(waiter_init);

void waiter_notify(struct task *task)
{
    /* The task may wait with a time limit or without one. */
    sched_interrupt_sleep(task);
    sched_wake_nopreempt(task);
}

static void waiter_wake(struct wait_entry *entry)
{
    struct waiter *w = list_entry(entry, struct waiter_entry, entry)->waiter;

    __atomic_store_n(&w->woken, true, __ATOMIC_SEQ_CST);
    waiter_notify(w->task);
}

void waiter_add(struct waiter *w, struct waiter_entry *e, struct wait_queue *q)
{
    e->waiter = w;
    wait_queue_add(q, &e->entry, waiter_wake);
}
EXPORT_SYMBOL(waiter_add);

void waiter_reset(struct waiter *w)
{
    __atomic_store_n(&w->woken, false, __ATOMIC_SEQ_CST);
}
EXPORT_SYMBOL(waiter_reset);

void waiter_sleep(struct waiter *w, u64 deadline)
{
    u64 flags = irq_save();

    if (deadline == WAIT_FOREVER) {
        sched_prepare_block_current();
    } else {
        u64 now = ktime_mono_ns();

        if (now >= deadline) {
            irq_restore(flags);
            return;
        }
        sched_prepare_sleep_current(deadline - now);
    }

    /* Whoever sets one of these wakes the task afterwards. That does nothing to
     * a task that has not blocked yet, so look only now that it has. */
    if (__atomic_load_n(&w->woken, __ATOMIC_SEQ_CST) ||
        signal_has_unblocked_action(w->task)) {
        sched_finish_sleep_current();
        sched_wake_nopreempt(w->task);
    }
    schedule();
    sched_finish_sleep_current();
    irq_restore(flags);
}
EXPORT_SYMBOL(waiter_sleep);

ssize_t file_wait_io(struct file *f, struct wait_queue *q,
                     file_attempt_fn attempt, void *buf, size_t count)
{
    struct waiter_entry entry;
    struct waiter w;
    ssize_t n = attempt(f, buf, count);

    if (n != -EAGAIN || (f->f_flags & O_NONBLOCK))
        return n;

    waiter_init(&w);
    waiter_add(&w, &entry, q);
    for (;;) {
        waiter_reset(&w);
        n = attempt(f, buf, count);
        if (n != -EAGAIN)
            break;
        if (signal_interrupted()) {
            n = -ERESTARTSYS;
            break;
        }
        waiter_sleep(&w, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
    return n;
}
