/*
 * fork.c - new processes and threads: fork(2), clone(2) and thread_create.
 */
#include <klog.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>
#include <uapi/errno.h>

/*
 * The child's entry point. It does not run the parent's code path from the top;
 * it iretq's straight back to the user's syscall return site with RAX = 0.
 */
static __noreturn void fork_child_start(void *arg)
{
    struct task *t = arg;

    klog_emit(KLOG_DEBUG, "process", "fork_child_start: pid=%u rip=%p rsp=%p",
          t->pid, (void *)(intptr_t)t->user_rip, (void *)(intptr_t)t->user_rsp);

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

static long clone_task(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid,
                       u64 tls, u64 caller_rip, u64 caller_rsp,
                       u64 caller_rflags, const struct fork_regs *fr,
                       u64 start, u64 start_arg)
{
    const u64 supported = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND |
                          CLONE_THREAD | CLONE_SETTLS | CLONE_PARENT_SETTID |
                          CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID;
    struct task *me = current_task();
    struct address_space *new_mm;
    struct task *child;
    bool do_copy = !(flags & CLONE_VM);

    if (!me || !me->mm)
        return -EFAULT;
    if (!fr || (flags & ~supported))
        return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM))
        return -EINVAL;
    if ((flags & CLONE_THREAD) &&
        (flags & (CLONE_VM | CLONE_SIGHAND)) != (CLONE_VM | CLONE_SIGHAND))
        return -EINVAL;
    if ((flags & CLONE_PARENT_SETTID) && !parent_tid)
        return -EFAULT;
    if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) && !child_tid)
        return -EFAULT;
    if ((flags & CLONE_PARENT_SETTID) &&
        user_write_range_prepare(me->mm, parent_tid, sizeof(u32)) < 0)
        return -EFAULT;
    if (start && (!child_stack || !user_range_ok(me->mm, start, 1)))
        return -EFAULT;

    if (do_copy) {
        new_mm = mm_fork(me->mm);
        if (!new_mm)
            return -ENOMEM;
    } else {
        new_mm = me->mm;
    }

    child = task_alloc(me->comm, new_mm);
    if (!child) {
        if (do_copy)
            mm_put(new_mm);
        return -ENOMEM;
    }
    if (do_copy)
        mm_put(new_mm);

    if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) &&
        user_write_range_prepare(new_mm, child_tid, sizeof(u32)) < 0) {
        task_put(child);
        return -EFAULT;
    }

    u64 user_stack = child_stack;
    if (start) {
        u64 return_address = 0;
        user_stack = ALIGN_DOWN(child_stack, 16) - sizeof(u64);
        if (copy_to_mm(new_mm, user_stack, &return_address,
                       sizeof(return_address)) < 0) {
            task_put(child);
            return -EFAULT;
        }
    }

    if (fd_table_inherit(child, me, (flags & CLONE_FILES) != 0) < 0) {
        task_put(child);
        return -ENOMEM;
    }

    task_inherit(child, me);
    child->tgid = (flags & CLONE_THREAD) ? me->tgid : child->pid;
    child->ppid = (flags & CLONE_THREAD) ? me->ppid : me->tgid;
    child->pgid = me->pgid;
    child->sid = me->sid;
    child->parent = me;
    if (flags & CLONE_SETTLS)
        child->fs_base = tls;

    child->user_fork_regs = *fr;
    child->user_rip = start ? start : caller_rip;
    child->user_rsp = start ? user_stack : (child_stack ? child_stack : caller_rsp);
    child->user_rflags = caller_rflags | (1ULL << 9);
    child->user_fork_regs.rip = child->user_rip;
    child->user_fork_regs.rsp = child->user_rsp;
    child->user_fork_regs.rflags = child->user_rflags;
    if (start)
        child->user_fork_regs.rdi = start_arg;
    if (flags & CLONE_CHILD_CLEARTID)
        child->clear_child_tid = child_tid;

    if (flags & CLONE_CHILD_SETTID) {
        u32 tid = child->tid;
        if (copy_to_mm(new_mm, child_tid, &tid, sizeof(tid)) < 0) {
            task_put(child);
            return -EFAULT;
        }
    }
    if ((flags & CLONE_PARENT_SETTID) &&
        copy_to_user(parent_tid, &child->tid, sizeof(child->tid)) < 0) {
        task_put(child);
        return -EFAULT;
    }

    child->thread_fn = fork_child_start;
    child->thread_arg = child;
    signal_inherit(child, me, (flags & CLONE_SIGHAND) != 0,
                   (flags & CLONE_THREAD) != 0);
    u64 child_flags = spinlock_irqsave(&task_all_lock);
    list_add_tail(&child->sibling, &me->children);
    refcount_inc(&child->refs);
    spinlock_unlock_irqrestore(&task_all_lock, child_flags);
    sched_add(child);
    return (long)child->tid;
}

long sys_fork(const struct fork_regs *fr)
{
    return clone_task(0, 0, 0, 0, 0, fr->rip, fr->rsp, fr->rflags, fr, 0, 0);
}

long sys_clone(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid, u64 tls,
               u64 caller_rip, u64 caller_rsp, u64 caller_rflags,
               const struct fork_regs *fr)
{
    return clone_task(flags, child_stack, parent_tid, child_tid, tls,
                      caller_rip, caller_rsp, caller_rflags, fr, 0, 0);
}

long sys_thread_create(u64 start, u64 arg, u64 child_stack, u64 tls,
               u64 parent_tid, u64 child_tid, const struct fork_regs *fr)
{
    if (!fr)
        return -EINVAL;
    return clone_task(CLONE_VM | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                      CLONE_SETTLS | CLONE_PARENT_SETTID |
                      CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID,
                      child_stack, parent_tid, child_tid, tls,
                      fr->rip, fr->rsp, fr->rflags, fr, start, arg);
}
