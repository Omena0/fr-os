/*
 * futex.c - waiting for a word in memory to change. See futex.h and futex(2).
 *
 * The tasks that wait are in a table, by the word that they wait for. A task first enters
 * itself and then looks at the word, and who changes the word does that before the wakeup.
 * So either the task sees the change, or the wakeup finds the task.
 */
#include <futex.h>
#include <ktime.h>
#include <list.h>
#include <mm.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>
#include <types.h>
#include <waitqueue.h>
#include <wall_clock.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

#define BUCKETS 64u             /* a power of two */

struct bucket {
    spinlock_t lock;
    struct list_head waiters;   /* the longest wait first */
};

/* A waiting task, on its stack. */
struct futex_waiter {
    struct list_head node;
    struct bucket *bucket;      /* changes with a requeue; NULL after the wakeup */
    struct mm_word word;
    u32 bits;
    struct waiter waiter;
};

static struct bucket buckets[BUCKETS];

static struct bucket *bucket_of(struct mm_word word)
{
    u64 hash = ((u64)word.object >> 4 ^ word.offset >> 2) * 0x9E3779B97F4A7C15ULL;
    struct bucket *b = &buckets[hash >> 58];

    _Static_assert(BUCKETS == 1u << (64 - 58), "the hash has a bucket for each value");
    return b;
}

static u64 bucket_lock(struct bucket *b)
{
    u64 flags = spinlock_irqsave(&b->lock);

    /* The table is all zero at first. */
    if (!b->waiters.next)
        list_init(&b->waiters);
    return flags;
}

static bool is_same(struct mm_word a, struct mm_word b)
{
    return a.object == b.object && a.offset == b.offset;
}

/* The word at an address of the current task. */
static long word_at(u64 address, struct mm_word *word)
{
    struct address_space *mm = current_task()->mm;
    u32 value;

    if (address % sizeof(u32))
        return -EINVAL;
    /* This also finds out whether anything is there. */
    if (copy_from_user(&value, address, sizeof(value)) < 0)
        return -EFAULT;
    *word = mm_word_at(mm, address);
    return 0;
}

static void enter(struct futex_waiter *w)
{
    struct bucket *b = bucket_of(w->word);
    u64 flags = bucket_lock(b);

    w->bucket = b;
    list_add_tail(&w->node, &b->waiters);
    spinlock_unlock_irqrestore(&b->lock, flags);
}

/* Returns false if somebody has woken the waiter, which took it out. Otherwise this does so
 * with `leave`, or makes it ready to sleep again. Nobody uses `w` any more after it is out. */
static bool still_waits(struct futex_waiter *w, bool leave)
{
    for (;;) {
        struct bucket *b = __atomic_load_n(&w->bucket, __ATOMIC_ACQUIRE);
        u64 flags;
        bool found;

        if (!b)
            return false;
        flags = bucket_lock(b);
        found = w->bucket == b;
        if (found && leave)
            list_del_init(&w->node);
        else if (found)
            waiter_reset(&w->waiter);
        spinlock_unlock_irqrestore(&b->lock, flags);
        if (found)
            return true;
    }
}

/* With the lock of its bucket held. */
static void wake_locked(struct futex_waiter *w)
{
    struct task *task = w->waiter.task;

    list_del_init(&w->node);
    /* The waiter may return as soon as it sees this, so the task has to stay for the rest. */
    task_get(task);
    w->waiter.woken = true;
    __atomic_store_n(&w->bucket, NULL, __ATOMIC_RELEASE);
    waiter_notify(task);
    task_put(task);
}

long futex_wait(u64 address, u32 expected, int clock, u64 deadline, u32 bits)
{
    struct futex_waiter w = { .bits = bits };
    struct waiter_entry changes = { 0 };
    u32 value;
    long rc;

    if (!bits)
        return -EINVAL;
    rc = word_at(address, &w.word);
    if (rc < 0)
        return rc;
    waiter_init(&w.waiter);
    if (clock == CLOCK_REALTIME && deadline != WAIT_FOREVER)
        waiter_add(&w.waiter, &changes, &wall_clock_changes);
    enter(&w);

    if (copy_from_user(&value, address, sizeof(value)) < 0)
        rc = -EFAULT;
    else if (value != expected)
        rc = -EAGAIN;
    while (!rc && still_waits(&w, false)) {
        if (signal_interrupted())
            rc = deadline == WAIT_FOREVER ? -ERESTARTSYS : -EINTR;
        else if (deadline != WAIT_FOREVER && clock_now(clock) >= deadline)
            rc = -ETIMEDOUT;
        else
            waiter_sleep(&w.waiter, deadline == WAIT_FOREVER ? WAIT_FOREVER
                                                             : clock_to_mono(clock, deadline));
    }
    wait_queue_remove(&changes.entry);
    /* A wakeup that came at the last moment counts, or it would be lost. */
    return still_waits(&w, true) ? rc : 0;
}

long futex_wake(u64 address, u32 count, u32 bits)
{
    struct list_head *pos, *next;
    struct mm_word word;
    struct bucket *b;
    long woken = 0, rc;
    u64 flags;

    if (!bits)
        return -EINVAL;
    rc = word_at(address, &word);
    if (rc < 0)
        return rc;

    b = bucket_of(word);
    flags = bucket_lock(b);
    list_for_each_safe(pos, next, &b->waiters) {
        struct futex_waiter *w = list_entry(pos, struct futex_waiter, node);

        if (woken >= count)
            break;
        if (is_same(w->word, word) && w->bits & bits) {
            wake_locked(w);
            woken++;
        }
    }
    spinlock_unlock_irqrestore(&b->lock, flags);
    if (woken)
        sched_preempt_if_outranked();
    return woken;
}

long futex_requeue(u64 address, u32 wake, u32 move, u64 target, const u32 *expected)
{
    struct list_head moved = LIST_HEAD_INIT(moved);
    struct list_head *pos, *next;
    struct bucket *from, *to, *first, *second;
    struct mm_word word, other;
    u32 woken = 0, requeued = 0, value;
    u64 flags, inner = 0;
    long rc = word_at(address, &word);

    if (rc < 0)
        return rc;
    rc = word_at(target, &other);
    if (rc < 0)
        return rc;

    from = bucket_of(word);
    to = bucket_of(other);
    first = from < to ? from : to;
    second = from < to ? to : from;
    flags = bucket_lock(first);
    if (second != first)
        inner = bucket_lock(second);

    if (expected && copy_from_user(&value, address, sizeof(value)) < 0) {
        rc = -EFAULT;
        goto out;
    }
    if (expected && value != *expected) {
        rc = -EAGAIN;
        goto out;
    }
    list_for_each_safe(pos, next, &from->waiters) {
        struct futex_waiter *w = list_entry(pos, struct futex_waiter, node);

        if (!is_same(w->word, word))
            continue;
        if (woken < wake) {
            wake_locked(w);
            woken++;
        } else if (requeued < move) {
            list_del(&w->node);
            list_add_tail(&w->node, &moved);
            w->word = other;
            __atomic_store_n(&w->bucket, to, __ATOMIC_RELEASE);
            requeued++;
        } else {
            break;
        }
    }
    /* Only now, as both words can be in the same bucket. */
    list_for_each_safe(pos, next, &moved) {
        list_del(pos);
        list_add_tail(pos, &to->waiters);
    }
    rc = (long)woken + requeued;
out:
    if (second != first)
        spinlock_unlock_irqrestore(&second->lock, inner);
    spinlock_unlock_irqrestore(&first->lock, flags);
    if (woken)
        sched_preempt_if_outranked();
    return rc;
}

/* ---------------------------------------------------------- the end of a task ----- */

/* The list is in the memory of the program, and can be long, in a circle or nonsense. */
#define ROBUST_LIST_MAX 2048u

/* The task had the lock at `address`, if its id is in there. */
static void release_robust(u64 address, u32 tid)
{
    u32 value;

    if (address % sizeof(u32) || copy_from_user(&value, address, sizeof(value)) < 0)
        return;
    while ((value & FUTEX_TID_MASK) == tid) {
        u32 seen = value;

        if (user_cmpxchg(address, &seen, (value & FUTEX_WAITERS) | FUTEX_OWNER_DIED) < 0)
            return;
        if (seen == value) {
            if (value & FUTEX_WAITERS)
                futex_wake(address, 1, FUTEX_BITSET_MATCH_ANY);
            return;
        }
        value = seen;
    }
}

static void release_robust_list(u64 head_address, u32 tid)
{
    struct robust_list_head head;
    u64 entry;

    if (copy_from_user(&head, head_address, sizeof(head)) < 0)
        return;
    entry = (u64)head.list.next;
    for (unsigned n = 0; n < ROBUST_LIST_MAX && entry != head_address; n++) {
        struct robust_list next;
        long rc = copy_from_user(&next, entry, sizeof(next));

        /* The one that the thread was about to take or drop may also be on the list. */
        if (entry != (u64)head.list_op_pending)
            release_robust(entry + (u64)head.futex_offset, tid);
        if (rc < 0)
            break;
        entry = (u64)next.next;
    }
    if (head.list_op_pending)
        release_robust((u64)head.list_op_pending + (u64)head.futex_offset, tid);
}

void futex_release(struct task *task)
{
    u64 list = task->robust_list, address = task->clear_child_tid;
    u32 zero = 0;

    task->robust_list = 0;
    task->clear_child_tid = 0;
    if (!task->mm)
        return;
    if (list)
        release_robust_list(list, task->tid);
    if (address && copy_to_user(address, &zero, sizeof(zero)) >= 0)
        futex_wake(address, 1, FUTEX_BITSET_MATCH_ANY);
}
