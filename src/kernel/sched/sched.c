/*
 * sched.c — the MLFQ scheduler.
 *
 * Per-CPU runqueue with deadline, RT priority array, eight MLFQ levels, and
 * the idle task. Selection is a strict cascade: deadline, RT, MLFQ, idle.
 *
 * Tick accounting: every tick charges exec_budget. Zero demotes one level and
 * recharges the new level's quantum. A voluntary yield does not recharge —
 * that asymmetry is the anti-gaming property.
 *
 * Aging: once per SCHED_AGING_INTERVAL ticks, runnable tasks in level L
 * waiting longer than L * MLFQ_AGE_TICKS are promoted one level with a fresh
 * quantum. The multiplier makes deeper tasks wait longer, so they drain toward
 * the top faster than new arrivals can pile on.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <klog.h>
#include <panic.h>
#include <kstring.h>
#include <percpu.h>
#include <pmm.h>
#include <task.h>
#include <sched.h>
#include <process.h>
#include <syscall.h>
#include <signals.h>

/* klog.h's KLOG_SUBSYSTEM macro collides with its own extern declaration of the
 * same name, so the subsystem tag is passed explicitly. */
#define SCHED_LOG(level, ...)                                                \
    do {                                                               \
        if ((level) >= klog_runtime_level)                         \
            klog_emit((level), "sched", __VA_ARGS__);          \
    } while (0)

/*
 * Pointers, not the run queues themselves. A struct runqueue is about 1.9 KiB
 * (the RT priority array is 100 doubly-linked heads), so 256 of them would be
 * half a megabyte of BSS — a third of the kernel image budget, spent on CPUs
 * that will never run here. Each CPU allocates its own in sched_init(), which
 * is where the per-CPU isolation actually has to be established anyway.
 */
struct runqueue *sched_runqueues[MAX_CPUS];

/* list.h provides list_entry but not the front-of-list accessor the dequeue
 * paths need; defined here rather than in list.h because that header is not
 * this subsystem's to change. */
#define sched_first_entry(head, type, member) \
    ((type *)((char *)((head)->next) - offsetof(type, member)))

/*
 * The migration list. A task placed here is on no CPU's run queue and is
 * claimed by whichever CPU next looks for work; that is how a wakeup that
 * landed on the wrong CPU gets to the right one without the waker taking the
 * destination's lock.
 */
static spinlock_t global_lock = SPINLOCK_INIT;
static struct list_head global_queue = LIST_HEAD_INIT(global_queue);
static volatile u64 global_count;

/*
 * Take a task off the migration list if it is on it.
 *
 * A task has one `rq_node` and therefore one place it can be linked, so
 * `on_rq` and `in_global` record which place that is and the invariant is that
 * at most one of them is set: a task is on a run queue, or on the migration
 * list, or on neither — never on both.
 *
 * The invariant is not free, and the reason is worth stating because it is not
 * obvious from either list operation. `rq_enqueue_locked()` re-initialises
 * `rq_node` before linking it, so enqueueing a task that is *still* linked in
 * `global_queue` does not splice it out of that list. `global_queue` is left
 * holding a pointer to a node whose prev/next now belong to a different list,
 * and both lists are corrupt from that instant: a later `global_pop()` walks
 * out of the migration list and into a run queue. Symmetrically, `global_push()`
 * linking a node a run queue already owns corrupts the run queue the same way.
 *
 * So both paths into a list go through here or through `global_push()`, and
 * each refuses a node that is already linked. That makes the invariant
 * structural: there is no sequence of calls that gives one task two owners.
 *
 * Called with the destination run queue's lock held, and it must be called
 * before `rq_enqueue_locked()` links anything. `global_lock` is therefore
 * always taken run-queue-then-global, which is the order `sched_set_affinity()`
 * already uses; no path in this file takes them the other way round.
 */
static void global_unlink_locked(struct task *t)
{
    if (!t->in_global)
        return;

    list_del_init(&t->rq_node);
    t->in_global = false;
    if (global_count)
        global_count--;
}

static void global_unlink(struct task *t)
{
    u64 flags = spinlock_irqsave(&global_lock);

    global_unlink_locked(t);
    spinlock_unlock_irqrestore(&global_lock, flags);
}

/*
 * Is there a runnable task waiting on the migration list?
 *
 * A predicate rather than a count of runnable entries, on purpose.
 * global_count stays the exact length of the list, which list_add and list_del
 * already maintain without any help, so its accounting cannot drift. A second
 * counter meaning "how many of those could run" would have to be updated by
 * every push, pop and unlink, and getting one of them wrong is a silent
 * under- or over-count rather than a crash — the kind of bug that shows up as a
 * CPU that is mysteriously busy.
 *
 * The cost is an O(n) walk of the migration list, where n is the number of
 * tasks migrated and not yet picked up. It runs at most once per hlt, and only
 * when the list is non-empty.
 *
 * It has to exist at all because sched_migrate() pushes any task that is on no
 * run queue, including one that is blocked. The idle loop asks this question to
 * decide whether to call schedule(), and schedule() cannot find work for a
 * blocked task, so asking on the list's length alone would leave the idle task
 * calling schedule(), finding nothing, and looping — a spin on the CPU that can
 * never reach the hlt below it.
 */
static bool global_has_runnable(u32 cpu)
{
    bool found = false;
    u64 flags = spinlock_irqsave(&global_lock);

    for (struct list_head *pos = global_queue.next; pos != &global_queue;
         pos = pos->next) {
        struct task *t = list_entry(pos, struct task, rq_node);

        if (t->rq_cpu == cpu &&
            !__atomic_load_n(&t->detached, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_RUNNABLE) {
            found = true;
            break;
        }
    }

    spinlock_unlock_irqrestore(&global_lock, flags);
    return found;
}

/* Per-CPU sleep lists, ordered by wake_tick. Short by design: a kernel this
 * size has tens of sleepers, not thousands, and a sorted insertion keeps the
 * expiry walk O(expired) instead of O(all). */
static spinlock_t sleep_lock[MAX_CPUS];
static struct list_head sleep_queue[MAX_CPUS];

/* Ticks since boot, per CPU. Kept per-CPU rather than read from a single
 * counter so two CPUs never write the same cache line on the tick path. */
static u64 cpu_ticks[MAX_CPUS];

/*
 * Whether this CPU has handed control to the scheduler. Before that point the
 * "current" task is a placeholder installed by sched_init(), and preemption
 * must not fire: the task being created is not finished being created, and
 * switching to it would strand its creator half-way through.
 */
static bool cpu_started[MAX_CPUS];

static inline u64 now_ticks(void)
{
    return cpu_ticks[this_cpu_id()];
}

u64 sched_now_ticks(void)
{
    return now_ticks();
}

u64 sched_now_ns(void)
{
    /* PIT runs at 100 Hz, so a tick is 10 ms. */
    return now_ticks() * 10000000ULL;
}

struct task *sched_idle_task(void)
{
    return (struct task *)this_cpu()->idle_task;
}

/*
 * Is this the idle task for the CPU we are running on?
 *
 * The idle task is never on a run queue: it is the task that runs when the
 * queue is empty, so putting it on the queue would make "the queue is empty"
 * unobservable and rq_pick_locked() would hand the CPU to a task that is
 * already running. Two separate paths used to enqueue it by mistake -- the
 * requeue of the outgoing task in schedule(), and any wakeup that happened
 * to name it -- and both deadlocked the system, so the test now lives at the
 * single choke point every link operation goes through.
 */
static inline bool task_is_idle(const struct task *t)
{
    return t && t == (const struct task *)this_cpu()->idle_task;
}

/* Forward: the idle task consults it before every hlt. */
static bool rq_has_work_locked(const struct runqueue *rq, const struct task *ignore);

/* ------------------------------------------------------------ idle task ----- */

static u64 idle_ticks;

/*
 * Release tasks whose context switch has already left their kernel stacks.
 * The retirement list is protected by rq->lock, but task_put() is not called
 * while holding it: the final put takes task_all_lock and tears down resources.
 */
static void sched_reap_retired(struct runqueue *rq)
{
    for (;;) {
        struct task *t;
        u64 flags = spinlock_irqsave(&rq->lock);

        if (list_empty(&rq->retired)) {
            spinlock_unlock_irqrestore(&rq->lock, flags);
            return;
        }

        t = list_entry(rq->retired.next, struct task, retire_node);
        list_del_init(&t->retire_node);
        spinlock_unlock_irqrestore(&rq->lock, flags);

        task_put(t);
    }
}

/*
 * The idle task. It is a real schedulable task rather than a special case in
 * schedule(), which means the "nothing is runnable" path is the same code as
 * every other path and cannot diverge from it.
 */
static __noreturn void idle_thread(void *arg)
{
	struct runqueue *rq = sched_runqueues[this_cpu_id()];

	UNUSED(arg);

	klog_emit(KLOG_DEBUG, "sched", "idle_thread: START pid=%u", current_task()->pid);

	for (;;) {
        u64 flags;

        sched_reap_retired(rq);
        flags = spinlock_irqsave(&rq->lock);

        /*
         * Nothing is runnable on this CPU, so this task — which is not on
         * any run queue itself, see sched_init() — can go to hlt.
         *
         * `ignore` is passed anyway. It is a backstop, not the mechanism:
         * no code path enqueues the idle task, so `rq_has_work_locked()`
         * can never see it. That is deliberate — see the note on
         * rq_pick_locked() — and it is what makes "the picker returned
         * NULL" mean exactly "no task is runnable" rather than "only the
         * idle task is left". If a future change does put the idle task on
         * a level, this test starts reporting work the queue does not have,
         * and the loop below spins on the CPU instead of ever reaching the
         * hlt. Better that than the reverse: a missed hlt costs a spin,
         * a spurious one costs the idle loop's reason to exist.
         */
        bool work = rq_has_work_locked(rq, rq->idle);

        spinlock_unlock_irqrestore(&rq->lock, flags);

        if (work || global_has_runnable(this_cpu_id())) {
            klog_emit(KLOG_DEBUG, "sched", "idle: work=%d global=%d, scheduling",
                      work, global_has_runnable(this_cpu_id()));
            schedule();
            continue;
        }

        /*
         * hlt with IF set across the halt. IF must be set: with IF clear
         * the CPU wakes for nothing and the halt is permanent. The two
         * must be in one asm block: written separately the compiler can
         * sink sti past hlt, leaving the halt with IF still clear.
         *
         * This is measured, not assumed. With hlt alone the CPU sat at
         * RIP=0xffffffff8000bf76 with RFLAGS=0x46 (IF clear) while
         * pic0 showed IRQ0 pending and unmasked. Forcing IF on at that
         * exact point made pit_irq fire immediately with no other change.
         */
        __asm__ volatile("sti; hlt" ::: "memory");

        idle_ticks++;
        per_cpu(idle_ticks)++;
    }
}

static struct task *idle_task_create(void)
{
    struct task *t = task_create_kernel(idle_thread, NULL, "swapper");

    if (!t)
        panic("cannot create the idle task");

    /*
     * PID 0. task_alloc() hands out from an atomic counter starting at 2,
     * so the idle task's own allocation is discarded and the identity
     * fixed up here: the idle task must not be waitable, killable, or
     * findable through a pid lookup.
     */
    t->pid = 0;
    t->tid = 0;
    t->tgid = 0;
    t->ppid = 0;
    t->pgid = 0;
    t->sid = 0;
    t->policy = SCHED_IDLE;
    t->mlfq_level = MLFQ_LEVELS - 1;
    t->nice = 19;
    t->reaped = true;
    return t;
}

/* ------------------------------------------------------------- rt array ----- */

static inline void rt_bitmap_set(struct rt_prio_array *rt, u32 prio)
{
    rt->bitmap[prio / 64] |= 1ULL << (prio % 64);
}

static inline void rt_bitmap_clear(struct rt_prio_array *rt, u32 prio)
{
    rt->bitmap[prio / 64] &= ~(1ULL << (prio % 64));
}

/* Highest set bit, or -1. Two words because 100 priorities do not fit in one. */
static inline int rt_bitmap_highest(const struct rt_prio_array *rt)
{
    if (rt->bitmap[1])
        return 64 + (63 - __builtin_clzll(rt->bitmap[1]));
    if (rt->bitmap[0])
        return 63 - __builtin_clzll(rt->bitmap[0]);
    return -1;
}

/* ------------------------------------------------------------ enqueue -------- */

/*
 * All queue manipulation happens with the run queue lock held. `head` selects
 * the end: the head of the list is the task that has waited longest at this
 * level, and putting a freshly woken I/O-bound task there is the interactive
 * latency win the design is after.
 */
static void rq_enqueue_locked(struct runqueue *rq, struct task *t, bool head)
{
    /*
     * The idle task is not a schedulable entity: it is what runs when the
     * queue is empty. Linking it here would make an empty queue
     * unobservable, rq_pick_locked() would hand the CPU to the task that
     * already holds it, and the system would spin through schedule() in a
     * tight loop without any task making progress -- the failure mode this
     * check exists to catch, because every one of its symptoms is invisible
     * in the log except as a repeating "switching from X to X" pair.
     */
    BUG_ON(task_is_idle(t));

    /*
     * Detach from the migration list before linking into this one. rq_node is
     * a single link and cannot be in two lists, and linking it without
     * detaching first leaves global_queue pointing at a node this queue now
     * owns. See global_unlink().
     */
    global_unlink(t);

    t->rq_cpu = this_cpu_id();
    t->on_rq = true;
    t->rq_node.prev = &t->rq_node;
    t->rq_node.next = &t->rq_node;
    rq->nr_running++;

    switch (t->policy) {
    case SCHED_DEADLINE: {
        /* Keep the list sorted by absolute deadline. Insertion is a
         * short walk because the list is the size of the RT workload,
         * and a sorted list means dequeue is a single pop_front with
         * no search at all. */
        struct list_head *pos = rq->deadline.next;

        while (pos != &rq->deadline) {
            struct task *o = list_entry(pos, struct task, rq_node);

            if (o->abs_deadline <= t->abs_deadline)
                break;
            pos = pos->next;
        }
        __list_add(&t->rq_node, pos->prev, pos);
        rq->deadline_count++;
        break;
    }
    case SCHED_FIFO:
    case SCHED_RR: {
        u32 prio = t->rt_priority;

        if (prio >= RT_PRIORITIES)
            prio = RT_PRIORITIES - 1;
        if (head)
            list_add(&t->rq_node, &rq->rt.queue[prio]);
        else
            list_add_tail(&t->rq_node, &rq->rt.queue[prio]);
        rt_bitmap_set(&rq->rt, prio);
        break;
    }
    default: {
        u8 level = t->mlfq_level;

        if (level >= MLFQ_LEVELS)
            level = MLFQ_LEVELS - 1;
        if (head)
            list_add(&t->rq_node, &rq->mlfq[level].head);
        else
            list_add_tail(&t->rq_node, &rq->mlfq[level].head);
        rq->mlfq[level].count++;
        rq->mlfq_bitmap |= 1u << level;
        break;
    }
    }
}

/*
 * Unlink a task from whichever queue holds it.
 *
 * The unlink comes first, deliberately. The RT branch below asks whether its
 * priority list is now empty in order to clear that priority's bitmap bit, and
 * the answer it needs is the state of the list *after* the task has left it —
 * asking before the unlink answers a question about a list that still contains
 * the task, so the last task at a priority never clears its bit, the bitmap
 * keeps saying that priority has work, and the next pick computes a task
 * pointer out of a sentinel node instead of out of a task.
 */
static void rq_dequeue_locked(struct runqueue *rq, struct task *t)
{
    list_del(&t->rq_node);
    t->on_rq = false;

    switch (t->policy) {
    case SCHED_DEADLINE:
        if (rq->deadline_count)
            rq->deadline_count--;
        break;
    case SCHED_FIFO:
    case SCHED_RR: {
        u32 prio = t->rt_priority;

        if (prio >= RT_PRIORITIES)
            prio = RT_PRIORITIES - 1;
        if (list_empty(&rq->rt.queue[prio]))
            rt_bitmap_clear(&rq->rt, prio);
        break;
    }
    default: {
        u8 level = t->mlfq_level;

        if (level >= MLFQ_LEVELS)
            level = MLFQ_LEVELS - 1;
        if (rq->mlfq[level].count)
            rq->mlfq[level].count--;
        if (rq->mlfq[level].count == 0)
            rq->mlfq_bitmap &= ~(1u << level);
        break;
    }
    }

    if (rq->nr_running)
        rq->nr_running--;
}

/*
 * First task on `head`, or NULL if the list is empty.
 *
 * A caller that got here through a non-zero count or a set bitmap bit must be
 * prepared for NULL: that is what "the summary and the list disagree" looks
 * like, and it has to be repaired by falling through to the next class. The
 * alternative — treating the head node as if it were a task — hands
 * sched_first_entry() a sentinel to subtract an offset from and produces a
 * pointer into the middle of struct runqueue, which the switch path would then
 * write through as if it were a struct task.
 */
static struct task *rq_first_locked(const struct list_head *head)
{
    if (list_empty(head))
        return NULL;
    return list_entry(head->next, struct task, rq_node);
}

/*
 * Dequeue the highest-priority runnable task, or NULL if there is none.
 *
 * NULL means "no run queue anywhere has a runnable task", and schedule() turns
 * that into "run idle". It does *not* mean "only the idle task is left": the
 * idle task is never enqueued at all. sched_init() installs it as rq->idle and
 * as the initial per-CPU `current`, and from there it runs on its own stack via
 * context_restore() without ever passing through a run queue. Keeping it off
 * the queues is what lets a NULL here be unambiguous, and it is also what keeps
 * the pick from ever handing back the task that is already running.
 *
 * Every task returned here came off a queue, and a task only reaches a queue
 * with state TASK_RUNNABLE — including via the migration list, where global_pop()
 * refuses anything else. So the return value is runnable by construction and the
 * caller does not re-check it.
 */
static inline bool rq_task_runnable(const struct task *t)
{
    return t &&
           !__atomic_load_n(&t->detached, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_RUNNABLE;
}

static struct task *rq_pick_locked(struct runqueue *rq)
{
    struct task *t;

    /*
     * Exit publishes detached/zombie before it waits for this runqueue lock
     * to remove the entry. Never dispatch a stale queue entry in that window.
     */
    while (rq->deadline_count) {
        t = rq_first_locked(&rq->deadline);
        if (!t) {
            rq->deadline_count = 0;
            break;
        }
        if (!rq_task_runnable(t)) {
            rq_dequeue_locked(rq, t);
            continue;
        }
        rq_dequeue_locked(rq, t);
        return t;
    }

    for (;;) {
        int prio = rt_bitmap_highest(&rq->rt);
        if (prio < 0)
            break;

        t = rq_first_locked(&rq->rt.queue[prio]);
        if (!t) {
            rt_bitmap_clear(&rq->rt, (u32)prio);
            continue;
        }
        if (!rq_task_runnable(t)) {
            rq_dequeue_locked(rq, t);
            continue;
        }
        rq_dequeue_locked(rq, t);
        return t;
    }

    while (rq->mlfq_bitmap) {
        u32 level = (u32)__builtin_ctz(rq->mlfq_bitmap);
        t = rq_first_locked(&rq->mlfq[level].head);

        if (!t) {
            rq->mlfq[level].count = 0;
            rq->mlfq_bitmap &= ~(1u << level);
            continue;
        }
        if (!rq_task_runnable(t)) {
            rq_dequeue_locked(rq, t);
            continue;
        }
        rq_dequeue_locked(rq, t);
        return t;
    }

    return NULL;
}

/*
 * Non-destructive "is there anything to run". The idle task needs the answer
 * without the side effect rq_pick_locked() has of removing what it found.
 *
 * `ignore` is the task asking, and it is skipped rather than counted: the only
 * caller that passes one is the idle loop, and a run queue whose only content
 * is the idle task is a run queue with no work on it.
 */
static bool rq_has_work_locked(const struct runqueue *rq, const struct task *ignore)
{
    u32 bitmap = rq->mlfq_bitmap;

    if (rq->deadline_count) {
        struct task *t = rq_first_locked(&rq->deadline);
        if (rq_task_runnable(t) && t != ignore)
            return true;
    }

    int prio = rt_bitmap_highest(&rq->rt);
    if (prio >= 0) {
        struct list_head *pos = rq->rt.queue[prio].next;
        while (pos != &rq->rt.queue[prio]) {
            struct task *t = list_entry(pos, struct task, rq_node);
            if (t != ignore && rq_task_runnable(t))
                return true;
            pos = pos->next;
        }
    }

    while (bitmap) {
        u32 level = (u32)__builtin_ctz(bitmap);
        struct list_head *pos = rq->mlfq[level].head.next;

        bitmap &= ~(1u << level);
        while (pos != &rq->mlfq[level].head) {
            struct task *t = list_entry(pos, struct task, rq_node);
            if (t != ignore && rq_task_runnable(t))
                return true;
            pos = pos->next;
        }
    }

    return false;
}

/* Does the run queue hold anything that outranks `t`? */
static bool rq_has_higher_locked(const struct runqueue *rq, const struct task *t)
{
    if (t->policy == SCHED_DEADLINE) {
        /* Among deadline tasks, only a strictly earlier deadline wins. */
        struct list_head *pos = rq->deadline.next;

        while (pos != &rq->deadline) {
            const struct task *o = list_entry(pos, struct task,
                              rq_node);

            if (rq_task_runnable(o) &&
                o->abs_deadline < t->abs_deadline)
                return true;
            pos = pos->next;
        }
        return false;
    }

    if (t->policy == SCHED_FIFO || t->policy == SCHED_RR) {
        if (rq->deadline_count) {
            struct list_head *pos = rq->deadline.next;
            while (pos != &rq->deadline) {
                struct task *candidate = list_entry(pos, struct task, rq_node);
                if (rq_task_runnable(candidate))
                    return true;
                pos = pos->next;
            }
        }
        int best = rt_bitmap_highest(&rq->rt);
        if (best <= (int)t->rt_priority)
            return false;
        struct list_head *pos = rq->rt.queue[best].next;
        while (pos != &rq->rt.queue[best]) {
            struct task *candidate = list_entry(pos, struct task, rq_node);
            if (rq_task_runnable(candidate))
                return true;
            pos = pos->next;
        }
        return false;
    }

    /* Normal work: any deadline or RT task, or a higher MLFQ level. */
    if (rq->deadline_count) {
        struct list_head *pos = rq->deadline.next;
        while (pos != &rq->deadline) {
            struct task *candidate = list_entry(pos, struct task, rq_node);
            if (rq_task_runnable(candidate))
                return true;
            pos = pos->next;
        }
    }

    int best_rt = rt_bitmap_highest(&rq->rt);
    if (best_rt >= 0) {
        struct list_head *pos = rq->rt.queue[best_rt].next;
        while (pos != &rq->rt.queue[best_rt]) {
            struct task *candidate = list_entry(pos, struct task, rq_node);
            if (rq_task_runnable(candidate))
                return true;
            pos = pos->next;
        }
    }

    u32 bitmap = rq->mlfq_bitmap;
    while (bitmap) {
        u32 best = (u32)__builtin_ctz(bitmap);
        struct list_head *pos = rq->mlfq[best].head.next;
        while (pos != &rq->mlfq[best].head) {
            struct task *candidate = list_entry(pos, struct task, rq_node);
            if (rq_task_runnable(candidate))
                return best < t->mlfq_level;
            pos = pos->next;
        }
        bitmap &= ~(1u << best);
    }

    return false;
}

/* --------------------------------------------------------- global queue ----- */

/*
 * Hand a task to the migration list.
 *
 * Refuses a node that is already linked, for the reason spelled out at
 * global_unlink(): a second list_add over a node another list still points at
 * corrupts that list, and nothing here can repair it afterwards because the
 * damage is already in the neighbour's pointers.
 *
 * `on_rq` is rejected too, so a caller that forgets to dequeue first fails to
 * move the task rather than quietly giving it two owners. Every caller in this
 * file dequeues before pushing; the check is the backstop, not the mechanism.
 * The remaining case this actually rejects is a second migration request for a
 * task whose first one has not been picked up yet.
 */
static void global_push_locked(struct task *t)
{
    if (t->in_global || t->on_rq ||
        __atomic_load_n(&t->detached, __ATOMIC_ACQUIRE))
        return;

    t->in_global = true;
    list_add_tail(&t->rq_node, &global_queue);
    global_count++;
}

static void global_push(struct task *t)
{
    u64 flags = spinlock_irqsave(&global_lock);

    global_push_locked(t);
    spinlock_unlock_irqrestore(&global_lock, flags);
}

/*
 * Claim one *runnable* task from the migration list, or NULL.
 *
 * Runnable is the whole content of that word here. sched_migrate() pushes every
 * task that is on no run queue, which includes one that is blocked, stopped,
 * still TASK_NEW, or currently running on another CPU: a migration request is
 * about placement, not about state. Adopting one of those here would put a
 * task the picker can return onto a run queue, and the switch to it would run a
 * task that is asleep, or one whose context frame was never built — with no
 * fault and no diagnostic, just a task executing when it has no business
 * executing. A non-runnable task therefore stays on the migration list, and
 * sched_wake() removes it from there when it becomes runnable.
 *
 * Returning NULL on a non-empty list is not a lost-wakeup risk. The list is
 * FIFO and this takes the head, so NULL means the head is not runnable; it
 * becomes runnable only via sched_wake(), and sched_wake() removes it from the
 * migration list itself rather than waiting for a drain.
 */
static struct task *global_pop(u32 cpu)
{
    struct task *t = NULL;
    struct list_head *pos;
    u64 flags = spinlock_irqsave(&global_lock);

    /*
     * Do not let an unrelated CPU consume the head entry. Also skip blocked
     * entries rather than allowing one sleeper at the head to starve every
     * runnable migration behind it.
     */
    list_for_each(pos, &global_queue) {
        struct task *candidate = list_entry(pos, struct task, rq_node);

        if (candidate->rq_cpu != cpu ||
            __atomic_load_n(&candidate->detached, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&candidate->state, __ATOMIC_ACQUIRE) != TASK_RUNNABLE)
            continue;

        /* Pin the object while it is temporarily on neither queue. */
        task_get(candidate);
        list_del_init(&candidate->rq_node);
        candidate->in_global = false;
        if (global_count)
            global_count--;
        t = candidate;
        break;
    }

    spinlock_unlock_irqrestore(&global_lock, flags);
    return t;
}

/* ------------------------------------------------------------- placement ---- */

u32 sched_select_cpu(const cpumask_t *mask, u32 preferred)
{
    if (!mask)
        return MAX_CPUS;

    if (preferred < MAX_CPUS && sched_runqueues[preferred] &&
        cpumask_test(mask, preferred))
        return preferred;

    for (u32 i = 0; i < MAX_CPUS; i++)
        if (sched_runqueues[i] && cpumask_test(mask, i))
            return i;

    return MAX_CPUS;
}

void sched_migrate(struct task *t, u32 cpu)
{
    if (!t)
        return;

    /*
     * rq_cpu is the lock owner for all queued/running tasks. A concurrent
     * migration or affinity change may move it while we are waiting for that
     * runqueue, so retry rather than changing membership under a stale lock.
     * Before a runqueue exists, global_lock is the sole owner.
     */
    for (;;) {
        u32 old_cpu = __atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE);
        struct runqueue *old_rq =
            old_cpu < MAX_CPUS ? sched_runqueues[old_cpu] : NULL;
        u64 rq_flags = 0;
        u64 global_flags;

        if (old_rq) {
            rq_flags = spinlock_irqsave(&old_rq->lock);
            if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != old_cpu) {
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
                continue;
            }
        }

        global_flags = spinlock_irqsave(&global_lock);
        if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != old_cpu) {
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            if (old_rq)
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
            continue;
        }

        if (cpu >= MAX_CPUS || !sched_runqueues[cpu] ||
            !cpumask_test(&t->cpumask, cpu))
            cpu = sched_select_cpu(&t->cpumask, old_cpu);
        if (cpu >= MAX_CPUS) {
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            if (old_rq)
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
            return;
        }

        if (old_rq && t->on_rq)
            rq_dequeue_locked(old_rq, t);

        __atomic_store_n(&t->rq_cpu, cpu, __ATOMIC_RELEASE);
        global_push_locked(t);

        spinlock_unlock_irqrestore(&global_lock, global_flags);
        if (old_rq)
            spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
        return;
    }
}

int sched_set_affinity(struct task *t, const cpumask_t *mask)
{
    if (!t || !mask || cpumask_empty(mask))
        return -EINVAL;

    u64 single = 0;
    u32 single_cpu = MAX_CPUS;
    u32 allowed_online = 0;

    for (u32 i = 0; i < MAX_CPUS; i++) {
        if (sched_runqueues[i] && cpumask_test(mask, i)) {
            allowed_online++;
            single_cpu = i;
        }
    }
    if (!allowed_online)
        return -EINVAL;
    if (allowed_online == 1 && single_cpu < 64)
        single = 1ULL << single_cpu;

    /*
     * Affinity and placement change together under the old runqueue lock.
     * Re-read rq_cpu after acquiring it so two concurrent affinity/migration
     * operations cannot update the task while holding different runqueues.
     */
    for (;;) {
        u32 old_cpu = __atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE);
        struct runqueue *old_rq =
            old_cpu < MAX_CPUS ? sched_runqueues[old_cpu] : NULL;
        u64 rq_flags = 0;
        u64 global_flags;

        if (old_rq) {
            rq_flags = spinlock_irqsave(&old_rq->lock);
            if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != old_cpu) {
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
                continue;
            }
        }

        global_flags = spinlock_irqsave(&global_lock);
        if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != old_cpu) {
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            if (old_rq)
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
            continue;
        }

        u32 destination = sched_select_cpu(mask, old_cpu);
        if (destination >= MAX_CPUS) {
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            if (old_rq)
                spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
            return -EINVAL;
        }

        cpumask_copy(&t->cpumask, mask);
        t->affinity_mask = single;

        if (old_rq && t->on_rq && !cpumask_test(mask, old_cpu))
            rq_dequeue_locked(old_rq, t);

        if (!cpumask_test(mask, old_cpu)) {
            __atomic_store_n(&t->rq_cpu, destination, __ATOMIC_RELEASE);
            global_push_locked(t);
        }

        spinlock_unlock_irqrestore(&global_lock, global_flags);
        if (old_rq)
            spinlock_unlock_irqrestore(&old_rq->lock, rq_flags);
        return 0;
    }
}

void sched_add(struct task *t)
{
    struct runqueue *rq = sched_runqueues[this_cpu_id()];
    u64 flags = spinlock_irqsave(&rq->lock);

    __atomic_store_n(&t->state, TASK_RUNNABLE, __ATOMIC_RELEASE);
    __atomic_store_n(&t->detached, false, __ATOMIC_RELEASE);
    t->last_run = now_ticks();
    rq_enqueue_locked(rq, t, false);

    /* A task that outranks what is running preempts it immediately. */
    bool preempt = cpu_started[this_cpu_id()] && rq->current &&
               rq_has_higher_locked(rq, rq->current);
    spinlock_unlock_irqrestore(&rq->lock, flags);

    if (preempt)
        schedule();
}

void sched_remove(struct task *t)
{
    if (!t)
        return;

    /*
     * rq_cpu identifies the lock that serializes this task's queue
     * membership. Migration may change it while we wait for the sampled
     * runqueue, so retry rather than removing under a stale lock.
     */
    for (;;) {
        u32 cpu = __atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE);
        struct runqueue *rq =
            cpu < MAX_CPUS ? sched_runqueues[cpu] : NULL;
        u64 rq_flags = 0;
        u64 global_flags;

        if (rq) {
            rq_flags = spinlock_irqsave(&rq->lock);
            if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != cpu) {
                spinlock_unlock_irqrestore(&rq->lock, rq_flags);
                continue;
            }
        }

        /*
         * Maintain the global lock order used by enqueue, migration and
         * affinity updates: runqueue first, migration list second. Before
         * runqueues exist, global_lock alone owns placement.
         */
        global_flags = spinlock_irqsave(&global_lock);
        if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != cpu) {
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            if (rq)
                spinlock_unlock_irqrestore(&rq->lock, rq_flags);
            continue;
        }

        if (rq && t->on_rq)
            rq_dequeue_locked(rq, t);
        global_unlink_locked(t);

        spinlock_unlock_irqrestore(&global_lock, global_flags);
        if (rq)
            spinlock_unlock_irqrestore(&rq->lock, rq_flags);
        return;
    }
}

/*
 * Drain the migration list. Called at the top of schedule() so a task whose
 * wakeup landed on the wrong CPU becomes visible locally without any
 * cross-CPU locking on the wakeup path itself.
 *
 * global_pop() only ever hands back a runnable task, so nothing admitted here
 * can be picked and switched to while it is asleep, still TASK_NEW, or running
 * on another CPU. It returns NULL on the first task it cannot take, which is
 * what bounds this loop: the list is FIFO, so the task left behind is the one
 * at the head, and it leaves the list through sched_wake() when it becomes
 * runnable rather than being skipped over.
 */
static void sched_drain_global(struct runqueue *rq)
{
    struct task *t;
    u32 cpu = this_cpu_id();

    while ((t = global_pop(cpu)) != NULL) {
        u64 flags = spinlock_irqsave(&rq->lock);

        /*
         * global_pop() releases global_lock before this runqueue is acquired.
         * During that hand-off, a wakeup can enqueue the same task locally, or
         * a second migration can put it back on the global list. Revalidate
         * both queue memberships and the destination here; otherwise the
         * hand-off can insert an already-queued task a second time (corrupting
         * the runqueue list and its accounting).
         */
        if (!__atomic_load_n(&t->detached, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_RUNNABLE &&
            __atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) == cpu &&
            !t->on_rq && !t->in_global &&
            cpumask_test(&t->cpumask, cpu)) {
            rq_enqueue_locked(rq, t, false);
        }
        spinlock_unlock_irqrestore(&rq->lock, flags);

        /* The temporary reference protects the global-to-local handoff. */
        task_put(t);
    }
}

/* ---------------------------------------------------------------- waking ---- */

static void sched_wake_task(struct task *t, bool preempt_current)
{
    if (!t || task_is_idle(t))
        return;

    /*
     * rq_cpu is changed only while holding its old runqueue lock (or
     * global_lock before that CPU has a runqueue). Sample it, take the
     * corresponding lock, then revalidate: otherwise a concurrent migration
     * can make us enqueue onto a queue that no longer owns this task.
     */
    for (;;) {
        u32 cpu = __atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE);
        struct runqueue *rq = cpu < MAX_CPUS ? sched_runqueues[cpu] : NULL;

        if (!rq) {
            u64 global_flags = spinlock_irqsave(&global_lock);

            if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != cpu) {
                spinlock_unlock_irqrestore(&global_lock, global_flags);
                continue;
            }

            task_state_t state =
                __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&t->detached, __ATOMIC_ACQUIRE) ||
                (state != TASK_BLOCKED && state != TASK_NEW &&
                 state != TASK_RUNNABLE)) {
                spinlock_unlock_irqrestore(&global_lock, global_flags);
                return;
            }

            cpu = sched_select_cpu(&t->cpumask, this_cpu_id());
            if (cpu >= MAX_CPUS) {
                spinlock_unlock_irqrestore(&global_lock, global_flags);
                return;
            }

            __atomic_store_n(&t->state, TASK_RUNNABLE, __ATOMIC_RELEASE);
            __atomic_store_n(&t->rq_cpu, cpu, __ATOMIC_RELEASE);
            global_push_locked(t);
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            return;
        }

        u64 flags = spinlock_irqsave(&rq->lock);
        if (__atomic_load_n(&t->rq_cpu, __ATOMIC_ACQUIRE) != cpu) {
            spinlock_unlock_irqrestore(&rq->lock, flags);
            continue;
        }

        task_state_t state = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
        bool detached = __atomic_load_n(&t->detached, __ATOMIC_ACQUIRE);
        if (detached ||
            (state != TASK_BLOCKED && state != TASK_NEW &&
             state != TASK_RUNNABLE)) {
            spinlock_unlock_irqrestore(&rq->lock, flags);
            return;
        }

        /*
         * Affinity can change only under this same runqueue lock. If the
         * current placement is no longer allowed, hand the now-runnable task
         * to the selected destination through the migration list rather than
         * silently violating its mask by falling back to this CPU.
         */
        if (!cpumask_test(&t->cpumask, cpu)) {
            u32 destination = sched_select_cpu(&t->cpumask, this_cpu_id());
            if (destination >= MAX_CPUS) {
                spinlock_unlock_irqrestore(&rq->lock, flags);
                return;
            }

            u64 global_flags = spinlock_irqsave(&global_lock);
            __atomic_store_n(&t->state, TASK_RUNNABLE, __ATOMIC_RELEASE);
            __atomic_store_n(&t->rq_cpu, destination, __ATOMIC_RELEASE);
            global_push_locked(t);
            spinlock_unlock_irqrestore(&global_lock, global_flags);
            spinlock_unlock_irqrestore(&rq->lock, flags);
            return;
        }

        if (!t->on_rq && t->mlfq_level > 0 && !t->io_boost &&
            t->policy != SCHED_FIFO && t->policy != SCHED_RR &&
            t->policy != SCHED_DEADLINE) {
            t->mlfq_level--;
            t->io_boost = 1;
            task_reset_budget(t);
        }

        if (!t->on_rq) {
            __atomic_store_n(&t->state, TASK_RUNNABLE, __ATOMIC_RELEASE);
            rq_enqueue_locked(rq, t, true);
            /* rq_enqueue_locked() writes the local CPU; preserve the owner. */
            __atomic_store_n(&t->rq_cpu, cpu, __ATOMIC_RELEASE);
        }

        bool preempt = cpu == this_cpu_id() &&
                       cpu_started[cpu] && rq->current &&
                       !__atomic_load_n(&rq->current->detached,
                                        __ATOMIC_ACQUIRE) &&
                       rq_has_higher_locked(rq, rq->current);
        spinlock_unlock_irqrestore(&rq->lock, flags);

        if (preempt && preempt_current)
            schedule();
        return;
    }
}

void sched_wake(struct task *t)
{
    sched_wake_task(t, true);
}

void sched_interrupt_sleep(struct task *t)
{
    u32 cpu;
    bool woke = false;
    u64 flags;

    if (!t)
        return;
    cpu = t->sleep_cpu;
    if (cpu >= MAX_CPUS)
        return;

    flags = spinlock_irqsave(&sleep_lock[cpu]);
    if (t->sleeping) {
        list_del(&t->sleep_node);
        list_init(&t->sleep_node);
        t->sleeping = false;
        woke = true;
    }
    spinlock_unlock_irqrestore(&sleep_lock[cpu], flags);

    if (woke)
        sched_wake_task(t, false);
}

u32 sched_task_cpu(struct task *t)
{
    if (!t)
        return 0;
    if (t->on_rq)
        return t->rq_cpu;
    return this_cpu_id();
}

/* ------------------------------------------------------------- switching ---- */

/*
 * Everything a switch has to do to `next` before control leaves this CPU,
 * except the switch itself. Returns the frame to resume `next` with.
 *
 * This is deliberately *not* the function that switches. It is the whole of the
 * switch bookkeeping, and schedule() calls it as an argument to
 * context_switch(), so that in schedule()'s instruction stream the switch is
 * followed by exactly one thing: the jump back to the top of the loop. See the
 * resume contract above schedule() for why that is the whole point.
 *
* FPU policy: save and restore on every switch, rather than tracking CR0.TS.
 * The lazy alternative costs a #NM on the first FPU instruction in every task
 * and needs a per-task "has this task ever used the FPU" bit that is wrong the
 * moment a task is preempted between the use and the save. 512 bytes on a switch
 * that already writes CR3 and the TSS RSP0 is not the bottleneck; being wrong
 * about register state is. The NULL guard below is only about a task that was
 * never given an fpu_state, not about whether it has used the FPU — a task that
 * has used it and a task that has not are treated identically.
 */
static u64 sched_switch_frame(struct task *prev, struct task *next)
{
    struct runqueue *rq = sched_runqueues[this_cpu_id()];

    if (prev == next)
        panic("scheduler switched to the task it is already running");

    rq->current = next;
    next->state = TASK_RUNNING;
    next->last_run = now_ticks();
    per_cpu(current) = next;
    per_cpu(ctx_switches)++;
    rq->nr_switches++;

    /*
     * The syscall entry path has no stack of its own to switch to: SYSCALL
     * does not change RSP, so the entry code loads whatever this field
     * says. Pointing it at the incoming task's stack is what makes a task
     * preempted mid-syscall find its own frame when it comes back.
     */
    syscall_set_kernel_stack((void *)((u64)next->kernel_stack +
                      TASK_KERNEL_STACK_SIZE));

    /*
     * Same for the "may this frame sysretq" flag. The slot is per-CPU, but
     * the fact belongs to the task: a task that exited set it false and
     * never returns, so the next task to run must not inherit that. Save
     * the outgoing task's copy and install the incoming task's, which is
     * what makes a task blocked in a syscall — wait4() being the one that
     * bites — able to return to user mode after the task that woke it has
     * had the CPU in between.
     */
    prev->in_syscall_frame = syscall_ret_to_user_get() != 0;
    syscall_ret_to_user_set(next->in_syscall_frame ? 1 : 0);

    /*
     * The same value goes into the TSS RSP0, which is where an interrupt
     * arriving on this CPU lands. Without this, two tasks preempted at
     * different moments would both have their interrupted frames on one
     * shared interrupt stack, and the second would overwrite the first —
     * a corruption that shows up as an unrelated task returning to a
     * nonsense continuation.
     */
    tss_set_kernel_stack((void *)((u64)next->kernel_stack +
                      TASK_KERNEL_STACK_SIZE));

    /* The address space changes only when the mm actually differs, so a
     * CLONE_VM thread switch costs no TLB flush at all.
     *
     * This runs *here*, before the call to context_switch() in schedule(),
     * and that ordering is the resume contract rather than an optimisation.
     * A suspended task's return address is the instruction after that call, so
     * anything the switch itself does has to have already happened by the time
     * the task comes back: CR3 here, the FPU below, both ahead of the frame
     * hand-off. Doing the write after the call instead would re-run the
     * outgoing pair's CR3 reload on the way back, installing the kernel PGD
     * over a process's own address space, and then fpu_save() into the wrong
     * task's save area.
     *
     * Verified in build/kernel.elf: `mov %rax,%cr3` at 0xffffffff8000b057,
     * `call context_switch` at 0xffffffff8000b08a, and one `jmp` after it. */
    if (prev->mm != next->mm) {
        if (next->mm)
            write_cr3(next->mm->pgd);
        else
            vmm_switch_to_kernel_pgd();
    }

    if (prev->fpu_state)
        fpu_save(prev->fpu_state);
    if (next->fpu_state)
        fpu_restore(next->fpu_state);

    return next->context_rsp;
}

__noreturn void sched_switch_to_new(struct task *t)
{
    context_restore(t->context_rsp);
}

/*
 * Pick something to run, and switch to it. Returns when the calling task is
 * scheduled again — which, because the switch suspends it inside this loop,
 * means it returns by resuming here rather than by returning to its caller.
 *
 * The resume point is the jump back to `reschedule:` at the top of the loop.
 * That satisfies two structural requirements:
 *
 *   1. It must not depend on CR3, because the resumed task runs with the
 *      address space the switch installed for it.
 *   2. It must be idempotent — re-entering the loop must not replay the
 *      switch bookkeeping.
 *
 * The pre-fix bug: __builtin_unreachable() after the call let GCC sink
 * vmm_switch_to_kernel_pgd() past the hand-off, so the resume path jumped
 * into the middle of the FPU sequence and two tasks ping-ponged forever.
 */
void schedule(void)
{
    struct runqueue *rq;
    struct task *prev;
    struct task *next;
    u64 flags;

    if (__atomic_load_n(&this_cpu()->preempt_count, __ATOMIC_ACQUIRE) != 0)
        return;

reschedule:
	/*
	 * Recomputed on every pass, including the pass taken on resumption:
	 * the only input that is still authoritative at this point is the
	 * per-CPU state, because the caller-saved half of this frame belongs to
	 * whichever task happened to run last.
	 */
	klog_emit(KLOG_DEBUG, "sched", "schedule: reschedule, current pid=%u", current_task() ? current_task()->pid : 0);
	rq = sched_runqueues[this_cpu_id()];
	prev = current_task();

    if (!rq || !prev)
        panic("schedule() before the scheduler was initialised");

    /*
     * A task resumed here is already executing on its own stack. Every task
     * on rq->retired has switched away, so reclaim its stack before selecting
     * another runnable task. This also handles back-to-back exits: the list
     * can hold several tasks if the idle context has not reached idle_thread
     * between switches.
     */
    sched_reap_retired(rq);

    /* Anything the migration list is holding is ours to adopt. */
    sched_drain_global(rq);

    /*
     * Pick first, requeue the outgoing task second.
     *
     * A running task is off the queue, so it can never be the one picked:
     * the only way it comes back onto a queue is here, and the only way it
     * stays off is if nothing else is runnable and it simply keeps running.
     *
     * On the resumption pass it is *not* off — the task was requeued on its
     * way out and that is the state it was suspended in — so it is taken
     * back off here, before the pick. Skipping this would leave the resumed
     * task both running and queued, and the pick below could hand it back to
     * itself.
     */
    flags = spinlock_irqsave(&rq->lock);
    if (prev->on_rq && !prev->in_global && prev->rq_cpu == this_cpu_id())
        rq_dequeue_locked(rq, prev);
    /* A prior no-next pass may have left the current task queued as runnable.
     * It is executing now, so normalize it to the running/off-queue state. */
    if (!task_is_idle(prev) && prev->state == TASK_RUNNABLE)
        prev->state = TASK_RUNNING;
    next = rq_pick_locked(rq);
    spinlock_unlock_irqrestore(&rq->lock, flags);

    /* `next` cannot be `prev`: `prev` is off the queue by now, and
     * rq_pick_locked() only ever returns linked tasks. */
    BUG_ON(next == prev);

    if (!next) {
        /* The running task stays off-queue when there is no competitor. */
		klog_emit(KLOG_DEBUG, "sched", "schedule: no next, prev pid=%u state=%d on_rq=%d det=%d",
			  prev->pid, (int)prev->state, (int)prev->on_rq, (int)prev->detached);
        /* A resumed task is normalized to TASK_RUNNING above. */
		if (prev->state == TASK_RUNNING && !prev->detached &&
            !task_is_idle(prev))
			return;
		/* The idle task keeps the CPU: it is the one thing that is
		 * runnable when nothing is, so returning here drops it back
		 * into its own hlt loop. */
		if (task_is_idle(prev))
			return;
		/*
		 * A task that *blocked* is a different case and must not take
		 * that return either. It is TASK_BLOCKED and off the queue, so
		 * returning would resume the syscall that just asked to sleep
		 * and spin it against an empty queue until an interrupt
		 * happens to fire. Hand it the CPU to the idle task instead;
		 * the wakeup that unblocks this task is what switches back.
		 *
		 * A task that just resumed here as `next` is TASK_RUNNING and
		 * already took the requeue-and-return above, so it never
		 * reaches this test.
		 */
		if (prev->state != TASK_BLOCKED)
			return;
		klog_emit(KLOG_DEBUG, "sched",
			  "schedule: blocked prev pid=%u yields cpu to idle",
			  prev->pid);
		next = rq->idle;
	}

    klog_emit(KLOG_DEBUG, "sched", "schedule: switching from pid=%u to pid=%u",
          prev->pid, next->pid);

    if (__atomic_load_n(&prev->state, __ATOMIC_ACQUIRE) == TASK_RUNNING &&
        !__atomic_load_n(&prev->detached, __ATOMIC_ACQUIRE) &&
        !task_is_idle(prev)) {
        prev->state = TASK_RUNNABLE;
        /* The aging pass measures the wait from the moment a task left
         * the CPU, so the timestamp is taken here rather than only in
         * the tick: a task that ran for a long time and then blocked
         * must not look starved the moment it wakes. */
        prev->last_run = now_ticks();
        flags = spinlock_irqsave(&rq->lock);
        if (cpumask_test(&prev->cpumask, this_cpu_id())) {
            rq_enqueue_locked(rq, prev, false);
        } else {
            u64 global_flags = spinlock_irqsave(&global_lock);
            prev->rq_cpu = sched_select_cpu(&prev->cpumask, this_cpu_id());
            global_push_locked(prev);
            spinlock_unlock_irqrestore(&global_lock, global_flags);
        }
        spinlock_unlock_irqrestore(&rq->lock, flags);
    }

    /*
     * The switch. This is the last instruction of the loop body other than
     * the jump below, and the frame published by context_switch() has that
     * jump's address as its return address — which is the entire resume
     * contract.
     *
     * `sched_switch_frame()` is an argument, so all of the bookkeeping runs
     * before the call. Nothing else may be placed after the call: the
     * `goto` has no operands and no memory traffic, so it is valid whatever
     * CR3 is, and the loop above it recomputes everything it needs.
     */
    context_switch(&prev->context_rsp, sched_switch_frame(prev, next));
    goto reschedule;
}

__noreturn void sched_stop_current(void)
{
	struct task *t = current_task();
	struct runqueue *rq = sched_runqueues[this_cpu_id()];

	/*
	 * The task is dead and its saved frame must never be resumed: whatever
	 * the C code below it was going to return into belongs to an object
	 * that is being freed. Switching away with no requeue is the only way
	 * to guarantee that.
	 */
	/*
	 * The state is deliberately left alone: a task that exited is a
	 * ZOMBIE, and wait4() is looking for exactly that. What stops it from
	 * being scheduled is that it is on no queue and `detached` is set, not
	 * the state.
	 */
     __atomic_store_n(&t->detached, true, __ATOMIC_RELEASE);

 	/*
 	 * The task's own copy is false (task_exit_current() cleared it before
 	 * calling here), and the per-CPU slot must agree with the task that is
 	 * about to run rather than the one that is leaving. The idle task is
 	 * the incoming one, so its copy is what gets installed — and since it
 	 * is false, the idle task must never be switched to from a syscall
 	 * entry expecting a sysretq.
 	 */
 	rq->idle->in_syscall_frame = false;
 	syscall_ret_to_user_set(0);

klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: pid=%u switching to idle=%p idle_pid=%u idle_context_rsp=%p",
 		  t->pid, (void *)rq->idle, rq->idle->pid, (void *)rq->idle->context_rsp);

	u64 flags = spinlock_irqsave(&rq->lock);

	/*
	 * Transfer the exiting task's live reference to the idle loop. The
	 * reference is dropped there, not here: this function is still executing
	 * on t's kernel stack, and a concurrent wait4() may already have dropped
	 * the parent-held reference.
	 */
	list_add_tail(&t->retire_node, &rq->retired);
	rq->current = rq->idle;
	rq->idle->state = TASK_RUNNING;
	spinlock_unlock_irqrestore(&rq->lock, flags);

	per_cpu(current) = rq->idle;

	/*
	 * The exiting task's address space and kernel stack have already been
	 * torn down by task_release_resources() before this function is entered:
	 * CR3 still holds the freed PML4 and the TSS/syscall kernel-stack slots
	 * still point at the freed kstack. A ring-3 interrupt or syscall entry
	 * arriving on either of those would land in reclaimed memory, so point
	 * all three at the idle task before handing the CPU off on its stack.
	 */
	void *idle_stack_top = (void *)((u64)rq->idle->kernel_stack +
					TASK_KERNEL_STACK_SIZE);
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: idle_stack_top=%p idle_mm=%p",
		  idle_stack_top, (void *)(rq->idle->mm ? rq->idle->mm->pgd : 0));
	syscall_set_kernel_stack(idle_stack_top);
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after syscall_set_kernel_stack");
	tss_set_kernel_stack(idle_stack_top);
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after tss_set_kernel_stack");

	if (rq->idle->mm)
		write_cr3(rq->idle->mm->pgd);
	else
		vmm_switch_to_kernel_pgd();
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after cr3 switch");
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after cr3 switch");
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after cr3 switch");

	if (rq->idle->fpu_state)
		fpu_restore(rq->idle->fpu_state);
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: after fpu_restore");

	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: about to context_restore idle");
	context_restore(rq->idle->context_rsp);
	/* context_restore() never returns: it pops the idle task's frame and
	 * ret's into idle_thread(). If it ever does, the switch is broken. */
	klog_emit(KLOG_DEBUG, "sched", "sched_stop_current: AFTER context_restore (BUG: should not reach)");
}

void sched_yield(void)
{
    struct task *t = current_task();

    if (!t)
        return;

    /*
     * A yield requeues at the tail of the current level with the budget
     * untouched. Deliberately no demotion and no budget reset: a yield is
     * the task saying "someone else may go now", not "I have used my
     * share". The tick accounting still charges it, so a task that
     * yields forever still reaches its budget and is demoted.
     */
    schedule();
}

void sched_prepare_block_current(void)
{
    struct task *t = current_task();

    if (!t)
        return;

    __atomic_store_n(&t->state, TASK_BLOCKED, __ATOMIC_RELEASE);
    sched_remove(t);
}

void sched_block_current(void)
{
    sched_prepare_block_current();
    schedule();
}

/* ---------------------------------------------------------------- tick ------ */

/*
 * Aging. Walks every level from the bottom up so that a promotion never moves
 * a task to a level the pass has already examined, which would let one pass
 * promote a task several levels and skip the accounting for the ones in
 * between.
 */
static void sched_aging_pass(struct runqueue *rq, u64 now)
{
    u64 flags = spinlock_irqsave(&rq->lock);

    for (int level = MLFQ_LEVELS - 1; level > 0; level--) {
        if (!rq->mlfq[level].count)
            continue;

        u64 threshold = (u64)level * MLFQ_AGE_TICKS;
        struct list_head *pos = rq->mlfq[level].head.next;

        while (pos != &rq->mlfq[level].head) {
            struct task *t = list_entry(pos, struct task, rq_node);
            struct list_head *next = pos->next;

            if (now - t->last_run > threshold) {
                rq_dequeue_locked(rq, t);
                t->mlfq_level = (u8)(level - 1);
                t->io_boost = 0;
                task_reset_budget(t);
                t->last_run = now;
                rq_enqueue_locked(rq, t, false);
            }
            pos = next;
        }
    }
    spinlock_unlock_irqrestore(&rq->lock, flags);
}

/* Hand every expired sleeper on this CPU back to the run queue. */
static void sched_wake_sleepers(struct runqueue *rq, u64 now)
{
    for (;;) {
        struct task *t = NULL;
        u64 flags = spinlock_irqsave(&sleep_lock[this_cpu_id()]);

        if (!list_empty(&sleep_queue[this_cpu_id()])) {
            struct task *cand = sched_first_entry(&sleep_queue[this_cpu_id()], struct task, sleep_node);

            if (cand->wake_tick <= now) {
                list_del(&cand->sleep_node);
                list_init(&cand->sleep_node);
                cand->sleeping = false;
                t = cand;
            }
        }
        spinlock_unlock_irqrestore(&sleep_lock[this_cpu_id()], flags);

        if (!t)
            return;
        sched_wake(t);
    }
}

/*
 * The timer tick. Runs on the CPU whose LAPIC fired, with interrupts off
 * (the interrupt entry already did that) and with the run queue lock taken
 * only for the shortest possible window.
 */
void sched_tick(void)
{
    struct runqueue *rq = sched_runqueues[this_cpu_id()];
    struct task *t = current_task();
    u64 now = ++cpu_ticks[this_cpu_id()];
    bool need_switch = false;

    rq->clock = now;

    if (!t) {
        /* No current task: the CPU is between init and sched_start(). */
        sched_wake_sleepers(rq, now);
        return;
    }

    /*
     * Charge the tick before deciding anything. The budget is the only
     * mechanism that distinguishes a task that uses the CPU from one that
     * blocks, so it has to be charged on every tick regardless of what the
     * rest of the tick decides to do.
     */
    t->total_ticks++;

    if (t->exec_budget)
        t->exec_budget--;

    if (t->policy == SCHED_FIFO || t->policy == SCHED_RR) {
        /* RT bandwidth: a task that has used its whole slice for the
         * period is pushed back into the MLFQ at the top until the
         * period rolls over. Without this, one RT task at priority 99
         * can take the machine to zero useful work. */
        t->rt_consumed++;
        if (t->rt_consumed >= RT_BUDGET_TICKS)
            t->rt_throttled = true;
        if ((now - t->rt_period_start) >= RT_PERIOD_TICKS) {
            t->rt_period_start = now;
            t->rt_consumed = 0;
            t->rt_throttled = false;
        }
        if (t->rt_slice)
            t->rt_slice--;
        if ((t->policy == SCHED_RR && t->rt_slice == 0) ||
            t->rt_throttled)
            need_switch = true;
    } else if (t->policy != SCHED_IDLE) {
        if (t->exec_budget == 0) {
            if (t->mlfq_level + 1 < MLFQ_LEVELS) {
                t->mlfq_level++;
                t->io_boost = 0;
            }
            /*
             * Promotion to the top resets the budget; demotion
             * recharges the new level's full quantum. Resetting on
             * demotion as well would let a task time its slice to
             * land just under the threshold and stay at level 0
             * indefinitely, which is the gaming the accounting
             * exists to stop.
             */
            task_reset_budget(t);
            need_switch = true;
        } else {
            /* Strict priority within the MLFQ: if anything better is
             * runnable, this task does not get the tick. */
            u64 flags = spinlock_irqsave(&rq->lock);

            need_switch = rq_has_higher_locked(rq, t);
            spinlock_unlock_irqrestore(&rq->lock, flags);
        }
    }

    sched_wake_sleepers(rq, now);

    if ((now % SCHED_AGING_INTERVAL) == 0)
        sched_aging_pass(rq, now);

    if (need_switch)
        schedule();
}

/* ------------------------------------------------------------- sleeping ----- */

static int sched_sleep_ns_common(u64 ns, bool interruptible)
{
    /*
     * wake_tick is in PIT ticks, and now_ticks() counts at 100 Hz: one tick
     * is 10 ms, not 1 ms. This used to round ns up to milliseconds and add
     * that to now_ticks(), so every sleep was ten times too long -- a 160 ms
     * game tick slept 1.6 s. Round up to a whole 10 ms tick instead.
     */
    u64 ticks = (ns + 9999999ULL) / 10000000ULL;
    u64 now = now_ticks();
    u64 flags = spinlock_irqsave(&sleep_lock[this_cpu_id()]);
    struct task *t = current_task();

    if (!t)
        return 0;

    /* Check while holding the sleep-list lock. A sender that queues a signal
     * after this check blocks on the same lock and removes the timer after the
     * task has published its sleeping state. */
    if (interruptible && signal_has_unblocked_action(t)) {
        spinlock_unlock_irqrestore(&sleep_lock[this_cpu_id()], flags);
        return 1;
    }

    if (ticks == 0)
        ticks = 1;

    /*
     * Set wake_tick BEFORE linking the node and releasing the lock.
     * This prevents a lost-wakeup race where the tick handler removes
     * the task from the sleep list before wake_tick is visible.
     */
    t->wake_tick = now + ticks;
    t->sleeping = true;
    t->sleep_cpu = this_cpu_id();

    /*
     * Insertion keeps the list sorted by wake_tick so the expiry walk
     * stops at the first sleeper that is not due, which makes waking O(due)
     * rather than O(sleepers).
     */
    struct list_head *pos = sleep_queue[this_cpu_id()].next;

    while (pos != &sleep_queue[this_cpu_id()]) {
        struct task *o = list_entry(pos, struct task, sleep_node);

        if (o->wake_tick > now + ticks)
            break;
        pos = pos->next;
    }
    __list_add(&t->sleep_node, pos->prev, pos);

    /*
     * Block and leave the run queue while the sleep lock is still held. A
     * timer tick between linking the node and sched_block_current() would
     * otherwise find the task due, remove it from the sleep list, call
     * sched_wake() on a task that is still runnable-on-rq (a no-op), and then
     * the task would block with no timer left to wake it. That lost wakeup
     * hung a child sleeping in a loop while its parent waited for it.
     *
     * Lock order is sleep_lock then rq->lock; the wake path takes them in the
     * same order (sleep_lock, release, rq->lock), so this cannot invert.
     */
    t->state = TASK_BLOCKED;
    sched_remove(t);
    spinlock_unlock_irqrestore(&sleep_lock[this_cpu_id()], flags);

    schedule();
    return interruptible && signal_has_unblocked_action(t) ? 1 : 0;
}

int sched_sleep_ns(u64 ns)
{
    return sched_sleep_ns_common(ns, false);
}

int sched_sleep_interruptible_ns(u64 ns)
{
    return sched_sleep_ns_common(ns, true);
}

int sched_wait_for(struct task *t, u64 ns)
{
    if (!t)
        return -ESRCH;
    if (t->state == TASK_ZOMBIE || t->detached)
        return 0;
    if (ns)
        return sched_sleep_ns(ns);
    sched_block_current();
    return 0;
}

/* ------------------------------------------------------------- policies ----- */

int sched_set_policy(struct task *t, u32 policy, u32 rt_priority,
             const struct sched_deadline_attr *dl)
{
    /*
     * Capability check. SCHED_FIFO at priority 99 lets a holder freeze
     * every other task on the machine, so it is a privileged operation
     * even though POSIX lets an unprivileged process lower its own
     * priority. Raising a task above the caller's own priority is what
     * makes it privilege; lowering is not, and rejecting both would make
     * the syscall useless for the cooperative use it was designed for.
     */
    if (policy == SCHED_FIFO || policy == SCHED_RR ||
        policy == SCHED_DEADLINE) {
        if (!(t->cred.caps & CAP_SYS_NICE))
            return -EPERM;
    }

    if (policy == SCHED_FIFO || policy == SCHED_RR) {
        if (rt_priority > RT_MAX_PRIORITY)
            return -EINVAL;
    }

    if (policy == SCHED_DEADLINE) {
        if (!dl || dl->period_ns == 0)
            return -EINVAL;
        /* runtime <= deadline <= period: the feasibility condition. */
        if (dl->runtime_ns > dl->deadline_ns ||
            dl->deadline_ns > dl->period_ns)
            return -EINVAL;
    }

    struct runqueue *home = sched_runqueues[t->rq_cpu < MAX_CPUS ? t->rq_cpu : 0];

    if (!home)
        return -ENODEV;

    u64 flags = spinlock_irqsave(&home->lock);
    bool was_queued = t->on_rq;

    if (was_queued)
        rq_dequeue_locked(home, t);

    t->policy = policy;
    if (policy == SCHED_FIFO || policy == SCHED_RR)
        t->rt_priority = rt_priority;
    if (policy == SCHED_DEADLINE && dl) {
        t->rt_runtime = dl->runtime_ns;
        t->deadline_ns = dl->deadline_ns;
        t->period_ns = dl->period_ns;
        t->abs_deadline = now_ticks() * 1000000ULL + dl->deadline_ns;
        /* Admission control, evaluated against the target CPU. */
        u64 util = (dl->runtime_ns * 100ULL) / dl->period_ns;

        if (home->deadline_util + util > DEADLINE_MAX_UTIL_PCT) {
            if (was_queued)
                rq_enqueue_locked(home, t, false);
            spinlock_unlock_irqrestore(&home->lock, flags);
            return -EBUSY;
        }
        home->deadline_util += util;
    }
    if (policy == SCHED_NORMAL || policy == SCHED_BATCH) {
        /* nice maps onto the starting level: 0 and below start at the
         * top, +19 starts at level 3, per the design. Demotion from
         * there is unchanged, so a nice'd task still earns its way
         * down. */
        s32 n = t->nice;

        t->mlfq_level = (u8)(n <= 0 ? 0 : (n > 3 ? 3 : n));
    }

    task_reset_budget(t);
    if (was_queued)
        rq_enqueue_locked(home, t, false);
    spinlock_unlock_irqrestore(&home->lock, flags);
    return 0;
}

/* ---------------------------------------------------------------- init ------ */

void sched_init(void)
{
    u32 cpu = this_cpu_id();
    struct runqueue *rq;

    rq = kmalloc_zeroed(sizeof(*rq));
    if (!rq)
        panic("cannot allocate a run queue");
    sched_runqueues[cpu] = rq;

    spinlock_init(&rq->lock);
    for (int i = 0; i < MLFQ_LEVELS; i++) {
        list_init(&rq->mlfq[i].head);
        rq->mlfq[i].count = 0;
    }
    for (int i = 0; i < RT_PRIORITIES; i++)
        list_init(&rq->rt.queue[i]);
    list_init(&rq->deadline);
    rq->mlfq_bitmap = 0;
    rq->deadline_count = 0;
    rq->nr_running = 0;
    rq->nr_switches = 0;
    rq->deadline_util = 0;
    list_init(&rq->retired);

    list_init(&sleep_queue[cpu]);
    spinlock_init(&sleep_lock[cpu]);

    struct task *idle = idle_task_create();
    rq->idle = idle;
    per_cpu(idle_task) = idle;
    per_cpu(current) = idle;
    per_cpu(in_scheduler) = true;
    rq->current = idle;
    idle->state = TASK_RUNNING;

    /*
     * Nothing is scheduled yet, but the syscall entry path needs a kernel
     * stack to land on, and the idle task is what is "running", so point it
     * at the idle task's own stack.
     */
    syscall_set_kernel_stack((void *)((u64)idle->kernel_stack +
                      TASK_KERNEL_STACK_SIZE));

    SCHED_LOG(KLOG_INFO, "scheduler up on cpu %u, idle task pid 0", cpu);
}

__noreturn void sched_start(void)
{
    struct runqueue *rq = sched_runqueues[this_cpu_id()];

    cpu_started[this_cpu_id()] = true;

    /*
     * Hand the CPU to the idle task's trampoline, on the idle task's own
     * stack. From here on the boot stack is never a running context, so
     * there is no frame anywhere that the scheduler could resume into
     * code that no longer makes sense.
     */
    per_cpu(current) = rq->idle;
    rq->current = rq->idle;
    rq->idle->state = TASK_RUNNING;
    syscall_set_kernel_stack((void *)((u64)rq->idle->kernel_stack +
                      TASK_KERNEL_STACK_SIZE));
    tss_set_kernel_stack((void *)((u64)rq->idle->kernel_stack +
                      TASK_KERNEL_STACK_SIZE));
    context_restore(rq->idle->context_rsp);
}
