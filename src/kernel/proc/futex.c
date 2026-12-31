#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <task.h>
#include <signals.h>
#include <sched.h>
#include <process.h>
#include <futex.h>
#include <klog.h>
#include <uapi/syscall.h>
#include <uapi/errno.h>

static spinlock_t futex_lock = SPINLOCK_INIT;
static struct list_head futex_waiters = LIST_HEAD_INIT(futex_waiters);

/* True if `node` appears in the circular list headed by `head`. Bounded so a
 * corrupt (self-referential) list cannot hang the caller: a node at the
 * bottom of an already-corrupt list is reported as linked, which is the safe
 * direction for the re-registration guard. */
static bool futex_node_linked(const struct list_head *node,
                              const struct list_head *head)
{
    const struct list_head *pos = head->next;
    unsigned guard = 0;

    while (pos != head) {
        if (pos == node)
            return true;
        if (pos->next == pos)
            return true;   /* corrupt entry ahead; assume the worst */
        pos = pos->next;
        if (++guard > 65536u)
            return true;   /* runaway list; do not spin */
    }
    return false;
}

static void futex_unregister(struct task *task)
{
    list_del(&task->futex_node);
    list_init(&task->futex_node);
    task->futex_mm = NULL;
    task->futex_address = 0;
    task->futex_waiting = false;
}

static long futex_wake_key(struct address_space *mm, u64 address, u32 count)
{
    struct list_head wake_list = LIST_HEAD_INIT(wake_list);
    long woken = 0;

    if (!count)
        return 0;

    u64 flags = spinlock_irqsave(&futex_lock);
    struct list_head *pos, *next;
    unsigned guard = 0;

    list_for_each_safe(pos, next, &futex_waiters) {
        struct task *task = list_entry(pos, struct task, futex_node);

        if (pos->next == pos) {
            /* A node that points at itself cannot be walked further. It is
             * dead bookkeeping, not a waiter; remove it so the list stays
             * traversable. */
            klog_emit(KLOG_WARN, "futex", "removing corrupt node pid=%u addr=%#lx",
                      task->pid, (unsigned long)task->futex_address);
            futex_unregister(task);
            continue;
        }
        if (task->futex_mm != mm || task->futex_address != address)
            continue;
        /*
         * The task is no longer protected by futex_waiters once this lock is
         * dropped. Hold a temporary reference across the wake-list handoff:
         * another CPU can run, exit and be reaped before sched_wake() uses
         * this pointer.
         */
        task_get(task);
        futex_unregister(task);
        list_add_tail(&task->futex_node, &wake_list);
        if (++woken >= count)
            break;
        if (++guard > 65536u)
            break;
    }

    spinlock_unlock_irqrestore(&futex_lock, flags);

    while (!list_empty(&wake_list)) {
        struct task *task = list_entry(wake_list.next, struct task, futex_node);

        list_del(&task->futex_node);
        list_init(&task->futex_node);
        sched_wake(task);
        task_put(task);
    }
    return woken;
}

long futex_wait_user(u64 address, u32 expected)
{
    struct task *task = current_task();
    u32 value;
    u64 flags;

    if (!task || !task->mm)
        return -ESRCH;
    if (address & (sizeof(u32) - 1))
        return -EINVAL;
    if (!user_range_ok(task->mm, address, sizeof(value)))
        return -EFAULT;

    for (;;) {
        if (copy_from_user(&value, address, sizeof(value)) < 0)
            return -EFAULT;
        if (value != expected)
            return -EAGAIN;

        flags = spinlock_irqsave(&futex_lock);
        if (copy_from_user(&value, address, sizeof(value)) < 0) {
            spinlock_unlock_irqrestore(&futex_lock, flags);
            return -EFAULT;
        }
        if (value != expected) {
            spinlock_unlock_irqrestore(&futex_lock, flags);
            return -EAGAIN;
        }

        /* A task must not register twice: a second list_add_tail of the same
         * node re-links it against itself and makes the waiters walk spin. A
         * stale registration means a non-futex wake (e.g. a parent waking a
         * TASK_BLOCKED child on exit) returned from schedule() without the
         * futex wake having removed the node. Drop it before re-registering,
         * which is exactly the correct behaviour for a lost wake. */
        if (task->futex_waiting || futex_node_linked(&task->futex_node, &futex_waiters)) {
            klog_emit(KLOG_WARN, "futex", "re-register pid=%u addr=%#lx waiting=%d",
                      task->pid, (unsigned long)address, (int)task->futex_waiting);
            futex_unregister(task);
            spinlock_unlock_irqrestore(&futex_lock, flags);
            continue;
        }

        if (signal_has_unblocked_action(task)) {
            spinlock_unlock_irqrestore(&futex_lock, flags);
            if (signal_interrupted())
                return -ERESTARTSYS;
            continue;
        }

        task->futex_mm = task->mm;
        task->futex_address = address;
        task->futex_waiting = true;
        list_add_tail(&task->futex_node, &futex_waiters);
        task->state = TASK_BLOCKED;
        sched_remove(task);
        spinlock_unlock_irqrestore(&futex_lock, flags);

        schedule();

        /* A real futex wake removed our node (futex_waiting is now false).
         * If it is still true, the wake did not come from this key: a child
         * exited, or there is a signal. Look at both the signal and the word
         * again. */
        flags = spinlock_irqsave(&futex_lock);
        if (!task->futex_waiting) {
            spinlock_unlock_irqrestore(&futex_lock, flags);
            return 0;
        }
        futex_unregister(task);
        spinlock_unlock_irqrestore(&futex_lock, flags);
    }
}

long futex_wake_user(u64 address, u32 count)
{
    struct task *task = current_task();

    if (!task || !task->mm)
        return -ESRCH;
    u32 value;

    if ((address & (sizeof(u32) - 1)) ||
        !user_range_ok(task->mm, address, sizeof(value)))
        return -EFAULT;

    /*
     * Range checks only exclude kernel addresses and integer overflow; they
     * do not prove that the word belongs to a mapped user VMA. FUTEX_WAKE
     * must validate the key just like FUTEX_WAIT, even when there are no
     * waiters (or count is zero), otherwise unmapped pointers silently pass.
     */
    if (copy_from_user(&value, address, sizeof(value)) < 0)
        return -EFAULT;

    return futex_wake_key(task->mm, address, count);
}

void futex_cancel_task(struct task *task)
{
    u64 flags;

    if (!task)
        return;

    /*
     * futex_waiting is protected by futex_lock. Reading it before acquiring
     * the lock races with futex_wake_key(), and can make cancellation observe
     * a stale membership state.
     */
    flags = spinlock_irqsave(&futex_lock);
    if (task->futex_waiting) {
        list_del(&task->futex_node);
        list_init(&task->futex_node);
        task->futex_waiting = false;
        task->futex_mm = NULL;
        task->futex_address = 0;
    }
    spinlock_unlock_irqrestore(&futex_lock, flags);
}

void futex_clear_child_tid(struct task *task)
{
    u32 zero = 0;
    u64 address;

    if (!task || !task->clear_child_tid || !task->mm)
        return;

    address = task->clear_child_tid;
    task->clear_child_tid = 0;
    if (user_memory_write(task->mm, address, &zero, sizeof(zero),
                          VM_READ | VM_WRITE | VM_USER) < 0)
        return;

    (void)futex_wake_key(task->mm, address, 1);
}
