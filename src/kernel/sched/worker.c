/*
 * worker.c - threads that do work for others. See worker.h.
 */
#include <export.h>
#include <panic.h>
#include <sched.h>
#include <task.h>
#include <uapi/errno.h>
#include <worker.h>

static struct list_head waiting = LIST_HEAD_INIT(waiting);
static bool can_start;          /* the scheduler is there */

/* ------------------------------------------------------------ the thread --- */

static struct work *take(struct worker *worker)
{
    u64 flags = spinlock_irqsave(&worker->lock);
    struct work *work = NULL;

    if (!list_empty(&worker->works)) {
        work = list_entry(worker->works.next, struct work, node);
        list_del(&work->node);
        work->queued = false;
    }
    worker->current = work;
    spinlock_unlock_irqrestore(&worker->lock, flags);
    return work;
}

static void worker_thread(void *arg)
{
    struct worker *worker = arg;
    struct waiter_entry entry;
    struct waiter waiter;
    u64 flags;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &worker->wake);
    for (;;) {
        struct work *work;

        waiter_reset(&waiter);
        while ((work = take(worker)) != NULL) {
            work->fn(work);     /* and then it may be gone */
            __atomic_store_n(&worker->current, NULL, __ATOMIC_SEQ_CST);
            wait_queue_wake(&worker->done);
        }
        if (__atomic_load_n(&worker->stop, __ATOMIC_SEQ_CST))
            break;
        waiter_sleep(&waiter, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
    /* The worker may be gone as soon as somebody sees this, so that is done under the
     * lock that worker_stop() takes last. */
    flags = spinlock_irqsave(&worker->lock);
    worker->ended = true;
    wait_queue_wake(&worker->done);
    spinlock_unlock_irqrestore(&worker->lock, flags);
}

static int create(struct worker *worker)
{
    struct task *task = task_create_kernel(worker_thread, worker, worker->name);

    if (!task)
        return -ENOMEM;
    worker->task = task;
    sched_add(task);
    return 0;
}

int worker_start(struct worker *worker, const char *name)
{
    *worker = (struct worker){ .name = name, .lock = SPINLOCK_INIT };
    list_init(&worker->works);
    list_init(&worker->node);
    wait_queue_init(&worker->wake);
    wait_queue_init(&worker->done);
    if (can_start)
        return create(worker);
    list_add_tail(&worker->node, &waiting);
    return 0;
}
EXPORT_SYMBOL(worker_start);

void workers_begin(void)
{
    struct worker *worker, *next;

    can_start = true;
    list_for_each_entry_safe(worker, next, &waiting, node) {
        list_del(&worker->node);
        list_init(&worker->node);
        if (create(worker) < 0)
            panic("no memory for the thread '%s'", worker->name);
    }
}

/* ----------------------------------------------------------- for others ---- */

bool worker_is_current(const struct worker *worker)
{
    return worker->task && worker->task == current_task();
}
EXPORT_SYMBOL(worker_is_current);

typedef bool (*worker_test)(struct worker *worker, struct work *work);

/* Sleep until `test` is true, which is called with the lock. */
static void wait_until(struct worker *worker, struct work *work, worker_test test)
{
    struct waiter_entry entry;
    struct waiter waiter;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &worker->done);
    for (;;) {
        u64 flags;
        bool ok;

        waiter_reset(&waiter);
        flags = spinlock_irqsave(&worker->lock);
        ok = test(worker, work);
        spinlock_unlock_irqrestore(&worker->lock, flags);
        if (ok)
            break;
        waiter_sleep(&waiter, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
}

static bool has_ended(struct worker *worker, struct work *work)
{
    (void)work;
    return worker->ended;
}

static bool is_idle(struct worker *worker, struct work *work)
{
    return !work->queued && worker->current != work;
}

void worker_stop(struct worker *worker)
{
    if (!worker->task) {        /* there was no scheduler yet */
        list_del(&worker->node);
        return;
    }
    __atomic_store_n(&worker->stop, true, __ATOMIC_SEQ_CST);
    wait_queue_wake(&worker->wake);
    wait_until(worker, NULL, has_ended);
}
EXPORT_SYMBOL(worker_stop);

void worker_queue(struct worker *worker, struct work *work)
{
    u64 flags = spinlock_irqsave(&worker->lock);

    if (!work->queued) {
        work->queued = true;
        list_add_tail(&work->node, &worker->works);
    }
    spinlock_unlock_irqrestore(&worker->lock, flags);
    wait_queue_wake(&worker->wake);
}
EXPORT_SYMBOL(worker_queue);

void worker_cancel(struct worker *worker, struct work *work)
{
    u64 flags = spinlock_irqsave(&worker->lock);

    if (work->queued) {
        list_del(&work->node);
        work->queued = false;
    }
    spinlock_unlock_irqrestore(&worker->lock, flags);
    if (!worker_is_current(worker))
        wait_until(worker, work, is_idle);
}
EXPORT_SYMBOL(worker_cancel);

void worker_run(struct worker *worker, struct work *work)
{
    if (worker_is_current(worker)) {
        work->fn(work);
        return;
    }
    worker_queue(worker, work);
    wait_until(worker, work, is_idle);
}
EXPORT_SYMBOL(worker_run);
