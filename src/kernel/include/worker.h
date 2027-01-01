/*
 * worker.h - a thread that does work for those who cannot wait, such as interrupt handlers.
 *
 * Work is done one after the other, in the order in which it was queued.
 */
#ifndef WORKER_H
#define WORKER_H

#include <list.h>
#include <spinlock.h>
#include <types.h>
#include <waitqueue.h>

struct task;
struct work;

typedef void (*work_fn)(struct work *work);

/* Part of what it is about, which has to stay until the function runs. The function may
 * queue it again, or free it. */
struct work {
    work_fn fn;
    struct list_head node;
    bool queued;
};

struct worker {
    const char *name;
    spinlock_t lock;
    struct list_head works;
    struct work *current;           /* what it is doing */
    struct task *task;
    bool stop, ended;
    struct wait_queue wake;         /* the thread */
    struct wait_queue done;         /* those who wait for it */
    struct list_head node;          /* of those who wait for the scheduler */
};

static inline void work_init(struct work *work, work_fn fn)
{
    *work = (struct work){ .fn = fn };
}

/* Work can be queued before the scheduler runs, and is done afterwards. */
int worker_start(struct worker *worker, const char *name);
/* Do what is queued, and end. May sleep. */
void worker_stop(struct worker *worker);

/* From anywhere. Work that is queued already is not queued twice. */
void worker_queue(struct worker *worker, struct work *work);
/* When this returns, the work is not queued and its function does not run. It must not be
 * queued again meanwhile. May sleep, and may be called by the worker itself. */
void worker_cancel(struct worker *worker, struct work *work);
/* Have it done and wait for that. The worker itself does it at once. */
void worker_run(struct worker *worker, struct work *work);

bool worker_is_current(const struct worker *worker);

/* From main.c, after sched_init(). */
void workers_begin(void);

#endif /* WORKER_H */
