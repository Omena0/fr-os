/*
 * fork.c - new processes and threads, for fork(2), clone(2), clone3(2) and thread_create.
 */
#include <fs_context.h>
#include <limits.h>
#include <pidfd.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>
#include <waitqueue.h>
#include <uapi/errno.h>

/*
 * The child's entry point. It does not run the parent's code path from the top;
 * it iretq's straight back to the user's syscall return site with RAX = 0.
 */
static __noreturn void fork_child_start(void *arg)
{
    struct task *t = arg;

    /*
     * RAX = 0 is the entire contract of fork's return value in the child.
     * Every other register is caller-saved across the syscall, so the
     * parent's own code has already promised not to rely on them.
     */
    t->thread_fn = NULL;
    t->thread_arg = NULL;
    /*
     * Restore the parent's callee-saved registers as well as the resume
     * point. ret_to_user() deliberately zeroes only the caller-saved set, so
     * rbx/rbp/r12-r15 would otherwise carry whatever the kernel call chain
     * left in them -- values the parent's compiled code still owns.
     */
    ret_to_user_regs(&t->user_fork_regs);
    __builtin_unreachable();
}

static bool flags_are_valid(u64 flags)
{
    const u64 supported = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_PIDFD |
                          CLONE_VFORK | CLONE_THREAD | CLONE_SETTLS | CLONE_PARENT_SETTID |
                          CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID | CLONE_CLEAR_SIGHAND;
    /* About things that there are not, or that are so anyway. */
    const u64 harmless = CLONE_SYSVSEM | CLONE_DETACHED | CLONE_UNTRACED | CLONE_IO;
    const u64 thread = CLONE_VM | CLONE_SIGHAND;

    if (flags & ~(supported | harmless))
        return false;
    if ((flags & CLONE_SIGHAND) && (!(flags & CLONE_VM) || (flags & CLONE_CLEAR_SIGHAND)))
        return false;
    return !(flags & CLONE_THREAD) ||
           ((flags & thread) == thread && !(flags & CLONE_PIDFD));
}

/* Nothing has to be undone for a bad address when this is asked first. */
static bool can_store(struct address_space *mm, bool wanted, u64 address)
{
    return !wanted || (address && user_write_range_prepare(mm, address, sizeof(u32)) == 0);
}

static struct wait_queue vfork_ends = WAIT_QUEUE_INIT(vfork_ends);

void process_vfork_done(struct task *t)
{
    if (__atomic_exchange_n(&t->vfork_child, false, __ATOMIC_ACQ_REL))
        wait_queue_wake(&vfork_ends);
}

/* The child uses the memory of this task, maybe even its stack, so only the end of the process
 * ends the wait before the child lets go. A handler has to wait as well. */
static void wait_for_vfork(struct task *me, struct task *child)
{
    struct waiter_entry entry;
    struct waiter waiter;
    u64 mask = me->sig_mask;

    me->sig_mask = ~SIG_UNBLOCKABLE;
    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &vfork_ends);
    for (;;) {
        waiter_reset(&waiter);
        if (!__atomic_load_n(&child->vfork_child, __ATOMIC_ACQUIRE) || signal_interrupted())
            break;
        waiter_sleep(&waiter, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
    me->sig_mask = mask;
}

/* What the child starts with in user mode. */
static int set_registers(struct task *child, const struct clone_request *rq,
                         const struct fork_regs *fr)
{
    struct fork_regs *regs = &child->user_fork_regs;
    const u64 return_address = 0;

    *regs = *fr;
    regs->rflags |= 1ULL << 9;
    if (rq->stack)
        regs->rsp = rq->stack;
    if (rq->start) {
        regs->rip = rq->start;
        regs->rdi = rq->argument;
        regs->rsp = ALIGN_DOWN(rq->stack, 16) - sizeof(u64);
        if (copy_to_mm(child->mm, regs->rsp, &return_address, sizeof(return_address)) < 0)
            return -EFAULT;
    }
    child->user_rip = regs->rip;
    child->user_rsp = regs->rsp;
    child->user_rflags = regs->rflags;
    return 0;
}

static struct task *child_alloc(struct task *me, u64 flags)
{
    struct address_space *mm = flags & CLONE_VM ? me->mm : mm_fork(me->mm);
    struct task *child = mm ? task_alloc(me->comm, mm) : NULL;

    if (!(flags & CLONE_VM))
        mm_put(mm);             /* the child has its own reference */
    return child;
}

/* Everything that can fail. On an error the caller drops the child. */
static long child_prepare(struct task *child, struct task *me, const struct clone_request *rq,
                          const struct fork_regs *fr)
{
    const u64 flags = rq->flags;
    long fd;

    if (!can_store(child->mm, flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID),
                   rq->child_tid) ||
        set_registers(child, rq, fr) < 0)
        return -EFAULT;
    if (fd_table_inherit(child, me, (flags & CLONE_FILES) != 0) < 0)
        return -ENOMEM;

    task_inherit(child, me);
    fs_context_inherit(child, me, (flags & CLONE_FS) != 0);
    child->tgid = (flags & CLONE_THREAD) ? me->tgid : child->pid;
    child->ppid = (flags & CLONE_THREAD) ? me->ppid : me->tgid;
    child->parent = me;
    if (flags & CLONE_SETTLS)
        child->fs_base = rq->tls;
    if (flags & CLONE_CHILD_CLEARTID)
        child->clear_child_tid = rq->child_tid;
    child->vfork_child = flags & CLONE_VFORK;
    child->thread_fn = fork_child_start;
    child->thread_arg = child;

    if ((flags & CLONE_CHILD_SETTID) &&
        copy_to_mm(child->mm, rq->child_tid, &child->tid, sizeof(child->tid)) < 0)
        return -EFAULT;
    if ((flags & CLONE_PARENT_SETTID) &&
        copy_to_user(rq->parent_tid, &child->tid, sizeof(child->tid)) < 0)
        return -EFAULT;
    if (flags & CLONE_PIDFD) {
        fd = pidfd_create(child, 0);
        if (fd < 0)
            return fd;
        if (copy_to_user(rq->pidfd, &(int){ (int)fd }, sizeof(int)) < 0) {
            fd_close(me, (int)fd);
            return -EFAULT;
        }
    }
    return 0;
}

long process_clone(const struct clone_request *rq, const struct fork_regs *fr)
{
    struct task *me = current_task();
    struct task *child;
    u64 irq;
    long rc;

    if (!me || !me->mm)
        return -EFAULT;
    if (!flags_are_valid(rq->flags) || rq->exit_signal < 0 || rq->exit_signal >= NSIG)
        return -EINVAL;
    if (!can_store(me->mm, rq->flags & CLONE_PARENT_SETTID, rq->parent_tid) ||
        !can_store(me->mm, rq->flags & CLONE_PIDFD, rq->pidfd) ||
        (rq->start && (!rq->stack || !user_range_ok(me->mm, rq->start, 1))))
        return -EFAULT;
    if (!limits_allow_task())
        return -EAGAIN;

    child = child_alloc(me, rq->flags);
    if (!child)
        return -ENOMEM;
    rc = child_prepare(child, me, rq, fr);
    if (rc < 0) {
        task_put(child);
        return rc;
    }

    /* From here on nothing fails, and the child counts as a live thread or process. */
    signal_inherit(child, me, (rq->flags & CLONE_SIGHAND) != 0,
                   (rq->flags & CLONE_THREAD) != 0);
    if (rq->flags & CLONE_CLEAR_SIGHAND)
        signal_drop_handlers(child);
    if (!(rq->flags & CLONE_THREAD))
        child->process->exit_signal = rq->exit_signal;

    irq = spinlock_irqsave(&task_all_lock);
    list_add_tail(&child->sibling, &me->children);
    refcount_inc(&child->refs);
    spinlock_unlock_irqrestore(&task_all_lock, irq);

    rc = (long)child->tid;
    if (rq->flags & CLONE_VFORK)
        task_get(child);
    sched_add(child);
    if (rq->flags & CLONE_VFORK) {
        wait_for_vfork(me, child);
        task_put(child);
    }
    return rc;
}
