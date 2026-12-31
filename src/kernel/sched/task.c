/*
 * task.c — task objects: allocation, identity, refcounting, teardown.
 *
 * Everything here is about the lifetime of a struct task. Scheduling decisions
 * live in sched.c; the only scheduling calls made from this file are the ones
 * that are inseparable from a state change (a task has to leave the run queue
 * before its object can be freed).
 *
 * The global task list exists for identity lookups — pid_to_task() is on the
 * fork, wait4 and exit paths — and is not used for scheduling, which is
 * strictly per-CPU.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <string.h>
#include <list.h>
#include <spinlock.h>
#include <klog.h>
#include <panic.h>
#include <kstring.h>
#include <percpu.h>
#include <task.h>
#include <sched.h>
#include <process.h>
#include <vfs.h>
#include <futex.h>
#include <syscall.h>
#include <tty.h>

KLOG_SUBSYSTEM("task");

/* PIDs. PID 0 is the idle task and PID 1 is init, so the counter starts at 2
 * and neither of those can ever collide with a user-visible pid. Allocation is
 * a single fetch-add: pids are dense and never reused, which is what makes a
 * pid from a log line interpretable after the fact. */
#define FIRST_USER_PID 2

static volatile u32 next_pid = FIRST_USER_PID;
spinlock_t task_all_lock = SPINLOCK_INIT;
struct list_head task_all_list = LIST_HEAD_INIT(task_all_list);

static u32 alloc_pid(void)
{
    return __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------------ alloc --- */

/*
 * Build the saved-register block a fresh task will resume into. It lives
 * at the top of the task's kernel stack, with `rip` pointing at
 * task_trampoline so the first switch looks like a return from
 * context_switch().
 */
static void *build_initial_frame(void *stack_top)
{
    /* 64 bytes: the frame base must be 16-byte aligned, and
     * sizeof(struct context) is 56, so landing on an exact
     * multiple would leave post-`ret` stack 8 mod 16 instead of the
     * ABI wants at function entry. The extra 8 bytes cost
     * nothing and keep the arithmetic obvious.
     */
    struct context *c = (struct context *)((u64)stack_top - 64);

    c->r15 = 0;
    c->r14 = 0;
    c->r13 = 0;
    c->r12 = 0;
    c->rbx = 0;
    c->rbp = 0;
    c->rip = (u64)task_trampoline;
    return c;
}

void task_rlimit_defaults(struct task *t)
{
    for (u32 i = 0; i < RLIMIT_NLIMITS; i++)
        t->rlim[i].rlim_cur = t->rlim[i].rlim_max = RLIM_INFINITY;

    t->rlim[RLIMIT_NOFILE].rlim_cur = t->rlim[RLIMIT_NOFILE].rlim_max = TASK_MAX_FDS;
    t->rlim[RLIMIT_STACK].rlim_cur = t->rlim[RLIMIT_STACK].rlim_max = 8ULL * 1024 * 1024;
    t->rlim[RLIMIT_NPROC].rlim_cur = t->rlim[RLIMIT_NPROC].rlim_max = 256;
    t->rlim[RLIMIT_CORE].rlim_cur = t->rlim[RLIMIT_CORE].rlim_max = 0;
}

struct task *task_alloc(const char *name, struct address_space *mm)
{
    struct task *t = kmalloc_zeroed(sizeof(*t));

    if (!t)
        return NULL;
    task_rlimit_defaults(t);

    t->pid = alloc_pid();
    t->tid = t->pid;
    t->tgid = t->pid;
    t->ppid = 0;
    t->pgid = t->pid;
    t->sid = t->pid;
    t->state = TASK_NEW;
    t->mm = mm;
    refcount_set(&t->refs, 1);

    /*
     * A task born into a process shares that process's address space; the
     * reference is what keeps it alive while this task holds it.
     */
    if (mm)
        mm_get(mm);

    t->kernel_stack = kstack_alloc(TASK_KERNEL_STACK_SIZE);
    if (!t->kernel_stack) {
        kfree(t, sizeof(*t));
        return NULL;
    }

    /*
     * FXSAVE writes 512 bytes and the allocation is a power of two larger
     * so a future XSAVE-format area needs no allocator change. The extra
     * 64 bytes cover the alignment adjustment below: kmalloc's guarantee is
     * 8-byte alignment, and fxsave wants 16.
     */
    u64 *fpu = kmalloc(TASK_FPU_STATE_SIZE + 64);
    if (!fpu) {
        kstack_free(t->kernel_stack);
        kfree(t, sizeof(*t));
        return NULL;
    }
    t->fpu_state = (u64 *)ALIGN_UP((u64)fpu, 64);
    /*
     * Initialise from the CPU's own state rather than from zero. A zeroed
     * FXSAVE image restored into a task gives that task an x87 control
     * word of 0 — every exception masked, no precision control set — and
     * an MXCSR of 0, which denormalises are trapped on. Capturing the
     * reset values the CPU came up with is both free and correct.
     */
    fpu_save(t->fpu_state);

    t->fdtable = fd_table_create();
    if (!t->fdtable) {
        kfree((void *)((u64)t->fpu_state & ~63ULL), TASK_FPU_STATE_SIZE + 64);
        kstack_free(t->kernel_stack);
        kfree(t, sizeof(*t));
        return NULL;
    }

    t->policy = SCHED_NORMAL;
    t->nice = 0;
    t->mlfq_level = 0;
    t->exec_budget = MLFQ_QUANTUM_0;
    t->context_rsp = (u64)build_initial_frame((void *)((u64)t->kernel_stack +
                            TASK_KERNEL_STACK_SIZE));

    list_init(&t->rq_node);
    list_init(&t->sleep_node);
    list_init(&t->futex_node);
    spinlock_init(&t->pipe_wait_lock);
    list_init(&t->pipe_wait_node);
    t->pipe_wait_pipe = NULL;
    t->pipe_wait_kind = 0;
    list_init(&t->sibling);
    list_init(&t->children);
    list_init(&t->all_node);
    list_init(&t->retire_node);

    cpumask_setall(&t->cpumask);
    t->affinity_mask = 0;
    t->cred.uid = 0;
    t->cred.gid = 0;
    t->cred.caps = 0;

    if (name)
        strlcpy(t->comm, name, TASK_COMM_LEN);
    else
        strlcpy(t->comm, "task", TASK_COMM_LEN);

    strlcpy(t->cwd, "/", sizeof(t->cwd));
    t->cwd_dentry = NULL;

    u64 flags = spinlock_irqsave(&task_all_lock);
    list_add_tail(&t->all_node, &task_all_list);
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    return t;
}

struct task *task_create_kernel(void (*fn)(void *), void *arg, const char *name)
{
    struct task *t = task_alloc(name, NULL);

    if (!t)
        return NULL;

    t->thread_fn = fn;
    t->thread_arg = arg;
    /* Kernel threads must never displace real work, so they start at the
     * bottom of the queue with a full budget there. */
    t->mlfq_level = MLFQ_LEVELS - 1;
    t->policy = SCHED_NORMAL;
    t->exec_budget = MLFQ_QUANTUM_7;
    return t;
}

void task_inherit(struct task *child, struct task *parent)
{
    child->ppid = parent->pid;
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    child->nice = parent->nice;
    child->policy = parent->policy;
    child->cred = parent->cred;
    memcpy(child->rlim, parent->rlim, sizeof(child->rlim));
    memcpy(child->sig_actions, parent->sig_actions, sizeof(child->sig_actions));
    child->sig_mask = parent->sig_mask;
    cpumask_copy(&child->cpumask, &parent->cpumask);
    child->affinity_mask = parent->affinity_mask;
    /*
     * A fork duplicates the address space, so the child gets its own copy of
     * the TLS block at the same address the parent's is at, and the same
     * thread pointer describes it. Copying the field rather than the
     * register is the point: the register holds whatever the *parent* last
     * installed, which is the same number here, but reading it would make
     * the child's state depend on whether the parent had run a syscall
     * since it was last switched to.
     */
    child->fs_base = parent->fs_base;
    child->mlfq_level = parent->mlfq_level;
    child->exec_budget = parent->exec_budget;
    child->io_boost = 1;
    memcpy(child->cwd, parent->cwd, sizeof(child->cwd));
    /* A fork shares the parent's working directory: the dentry is
     * refcounted, so both tasks hold a reference to the same object. */
    if (parent->cwd_dentry)
        child->cwd_dentry = vfs_dentry_get(parent->cwd_dentry);
    else
        child->cwd_dentry = NULL;
}

/*
 * The two halves of moving a thread pointer between the register and the task.
 *
 * MSR_FS_BASE is per-CPU and a thread pointer is per-task, so the scheduler
 * calls these either side of a switch, next to the CR3 and FPU handling it
 * already does there. Keeping them here rather than in sched.c is what lets
 * the ring-3 entry path in interrupt_entry.S use the same one, instead of
 * growing a second copy of the write.
 */
void task_load_fs_base(struct task *t)
{
    if (t)
        wrmsr(MSR_FS_BASE, t->fs_base);
}

void task_save_fs_base(struct task *t)
{
    if (t)
        t->fs_base = rdmsr(MSR_FS_BASE);
}

/*
 * Load the running task's thread pointer into MSR_FS_BASE. This is the one
 * entry point that takes no task, because it is the one the ring-3 return path
 * can actually use.
 *
 * ret_to_user() in interrupt_entry.S is reached from two places that need it:
 *
 *   - process_enter_user(), for a process's *first* entry. FS is still whatever
 *     the last process left there, so without this the process would run on a
 *     thread pointer that belongs to somebody else. It happens to be harmless
 *     for a process whose startup calls arch_prctl, and fatal for one that
 *     does not -- the failure surfaces as a read of another process's memory.
 *
 *   - fork_child_start(), for every forked child. This is the load-bearing
 *     case: the child resumes at its parent's syscall return site with RAX=0
 *     and never re-runs crt1, so nothing will ever call arch_prctl on its
 *     behalf. Without the load the child's first `__thread` access -- and libc
 *     reaches for errno on the first failing call -- is a read through the
 *     parent's thread pointer.
 *
 * NULL-safe by delegation: before the scheduler starts there is no current task
 * and this leaves MSR_FS_BASE alone.
 */
void task_load_fs_current(void)
{
    task_load_fs_base(current_task());
}

/*
 * A task promoted to level 0, a new task, or a task whose budget was reset by
 * an aging boost all get the full quantum of their level rather than whatever
 * was left of the previous one. Halving the remaining budget on demotion (as
 * opposed to resetting it) would let a task that has already burned most of a
 * slice skip the demotion penalty by timing its yield, which is exactly the
 * gaming the design is meant to prevent.
 */
void task_reset_budget(struct task *t)
{
    static const u64 quantum[MLFQ_LEVELS] = {
        MLFQ_QUANTUM_0, MLFQ_QUANTUM_1, MLFQ_QUANTUM_2, MLFQ_QUANTUM_3,
        MLFQ_QUANTUM_4, MLFQ_QUANTUM_5, MLFQ_QUANTUM_6, MLFQ_QUANTUM_7,
    };

    u8 level = t->mlfq_level;

    if (level >= MLFQ_LEVELS)
        level = MLFQ_LEVELS - 1;
    t->exec_budget = quantum[level];
    t->rt_slice = RT_RR_QUANTUM;
}

/* ---------------------------------------------------------------- lookup ---- */

struct task *current_task(void)
{
    return (struct task *)this_cpu()->current;
}

struct task *task_find_by_pid(u32 pid)
{
    struct task *found = NULL;
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct list_head *pos;

    list_for_each(pos, &task_all_list) {
        struct task *t = list_entry(pos, struct task, all_node);

        if (t->pid == pid && !t->reaped) {
            task_get(t);
            found = t;
            break;
        }
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return found;
}

struct task *task_find_by_tid(u32 tid)
{
    struct task *found = NULL;
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct list_head *pos;

    list_for_each(pos, &task_all_list) {
        struct task *t = list_entry(pos, struct task, all_node);

        if (t->tid == tid && !t->reaped) {
            task_get(t);
            found = t;
            break;
        }
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return found;
}

void task_for_each(int (*fn)(struct task *, void *), void *arg)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct list_head *pos, *tmp;

    list_for_each_safe(pos, tmp, &task_all_list)
        fn(list_entry(pos, struct task, all_node), arg);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
}

/*
 * Move every child of a dying parent to new_parent.
 *
 * task_all_lock must be held by the caller: sibling links and parent pointers
 * are one relationship and must change together with wait4() and task exit.
 * Returns true if at least one moved child was already a zombie, so the new
 * parent may need waking after the lock is released.
 */
bool task_reparent_children_locked(struct task *old_parent,
                                  struct task *new_parent)
{
    bool has_zombie = false;

    if (!old_parent || old_parent == new_parent)
        return false;

    while (!list_empty(&old_parent->children)) {
        struct task *child = list_entry(old_parent->children.next,
                                        struct task, sibling);

        list_del_init(&child->sibling);
        child->parent = new_parent;
        child->ppid = new_parent ? new_parent->pid : 0;

        if (new_parent)
            list_add_tail(&child->sibling, &new_parent->children);
        if (child->state == TASK_ZOMBIE)
            has_zombie = true;
    }

    return has_zombie;
}

/* ------------------------------------------------------------- lifecycle ---- */

void task_set_state(struct task *t, task_state_t state)
{
    t->state = state;
}

void task_get(struct task *t)
{
    refcount_inc(&t->refs);
}

/*
 * Release everything a dead task owns. Order matters: the address space is
 * dropped before the kernel stack, because the stack is mapped in the direct
 * map and the fault that would report the mistake is far away from where it is
 * made.
 */
void task_release_resources(struct task *t)
{
    /* A thread that another one ends may be in a blocking call. Nothing it
     * waits for may keep a pointer to it. */
    pipe_cancel_task(t);
    tty_cancel_task(t);
    sched_cancel_sleep(t);

    if (t->fdtable) {
        fd_table_put(t->fdtable);
        t->fdtable = NULL;
    }

    if (t->mm) {
        mm_put(t->mm);
        t->mm = NULL;
    }

    if (t->fpu_state) {
        kfree((void *)((u64)t->fpu_state & ~63ULL),
              TASK_FPU_STATE_SIZE + 64);
        t->fpu_state = NULL;
    }

    /*
     * Release screen ownership when this task exits.
     */
    if (tty_screen_owned() && tty_screen_owner_pid() == t->pid) {
        tty_screen_release();
    }

    /* Dropped at exit, not at the final task_put(): it may be the last use of a
     * removed directory, and freeing that does disk I/O. */
    vfs_dentry_put(t->cwd_dentry);
    t->cwd_dentry = NULL;

    /*
     * The kernel stack is deliberately NOT freed here. A task that has
     * exited is still running on its own stack — task_exit_current() calls
     * this function and then continues to sched_stop_current(), which
     * switches away. Freeing the stack before the switch would hand the
     * CPU a freed page. The parent reaps the zombie through task_put(),
     * whose refcount-zero path calls this function again and frees the
     * stack then, when it is safe.
     */
}

void task_put(struct task *t)
{
    bool release;

    if (!t)
        return;

    /*
     * Lookup acquires references while holding this same lock. Keep the
     * decrement and removal from task_all_list in one critical section:
     * decrementing to zero before taking the lock lets a concurrent lookup
     * resurrect a zero-reference object that is already on its way to free.
     */
    u64 flags = spinlock_irqsave(&task_all_lock);
    release = refcount_dec_and_test(&t->refs);
    if (release)
        list_del(&t->all_node);
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    if (!release)
        return;

    task_release_resources(t);
    /* Free the kernel stack last. task_release_resources() deliberately
     * does not free it: a task that has exited is still running on its
     * own stack until sched_stop_current() switches away, and freeing it
     * earlier would hand the CPU a freed page. Here the task is gone, so
     * it is safe. */
    if (t->kernel_stack) {
        kstack_free(t->kernel_stack);
        t->kernel_stack = NULL;
    }
    kfree(t, sizeof(*t));
}

__noreturn void task_trampoline(void)
{
    struct task *t = current_task();
    void (*fn)(void *) = t->thread_fn;
    void *arg = t->thread_arg;

    /*
     * fn is loaded before the call and not re-read afterwards: the callee
     * may exit this task, and reading through `t` after that would be
     * reading a freed object.
     */
    if (fn)
        fn(arg);

    task_exit_current(0);
    __builtin_unreachable();
}

__noreturn void task_exit_current(int code)
{
    struct task *t = current_task();

    if (!t)
        panic("task_exit_current with no current task");

    klog_emit(KLOG_DEBUG, "task", "task_exit_current: pid=%u code=%d parent=%p",
          t->pid, code, (void *)t->parent);

        futex_cancel_task(t);
        futex_clear_child_tid(t);
    t->exit_code = code;

    /*
     * A zombie remains on its parent's child list until wait4() reaps it.
     * Reparent our own children before this task can be reaped: otherwise
     * their raw parent pointers would outlive the parent task object.
     *
     * The wait4 scan-and-block transition uses task_all_lock too. We publish
     * the zombie and capture referenced wake targets under that lock, then
     * wake them after unlocking. A waiter either sees the zombie under the
     * lock or becomes blocked before this exit path can publish it.
     */
    struct task *init = task_find_by_pid(1);
    struct task *parent = NULL;
    int parent_state = -1;
    bool wake_init = false;

    if (init == t) {
        task_put(init);
        init = NULL;
    }

    u64 flags = spinlock_irqsave(&task_all_lock);
    __atomic_store_n(&t->state, TASK_ZOMBIE, __ATOMIC_RELEASE);
    __atomic_store_n(&t->detached, true, __ATOMIC_RELEASE);
    t->reaped = false;

    wake_init = task_reparent_children_locked(t, init);

    if (t->parent && t->parent != t) {
        struct list_head *pos;

        /* Never dereference a raw parent pointer until it is found alive in
         * task_all_list, which task_put() removes under this same lock. */
        list_for_each(pos, &task_all_list) {
            struct task *candidate = list_entry(pos, struct task, all_node);

            if (candidate == t->parent && !candidate->reaped) {
                parent = candidate;
                task_get(parent);
                parent_state = (int)parent->state;
                break;
            }
        }
    }

    sched_remove(t);
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    if (parent && (parent_state == (int)TASK_BLOCKED ||
                   parent_state == (int)TASK_RUNNABLE))
        sched_wake(parent);
    if (init && wake_init && init->state == TASK_BLOCKED)
        sched_wake(init);

    if (parent)
        task_put(parent);
    if (init)
        task_put(init);

    /*
     * Release the address space and descriptors now rather than at reap
     * time: a process that has exited should not keep its page tables
     * pinned for as long as its parent takes to notice.
     */
    task_release_resources(t);

    klog(KLOG_DEBUG, "task %u exited with %d", t->pid, code);

    /*
     * Tell the syscall entry path that this task's frame, if it is sitting
     * in one, must not be returned to. Must happen before the switch away:
     * after it, the code that would set the flag belongs to a task this CPU
     * is no longer running.
     */
    klog_emit(KLOG_DEBUG, "task", "task %u about to abandon frame", t->pid);
    t->in_syscall_frame = false;
    syscall_abandon_frame();

    klog_emit(KLOG_DEBUG, "task", "task %u about to stop current", t->pid);
    /* Hands the CPU to someone else and never comes back. */
    sched_stop_current();
}

void *task_bootstrap_stack_top(void)
{
    static void *boot_stack;

    if (!boot_stack)
        boot_stack = kstack_alloc(TASK_KERNEL_STACK_SIZE);
    return boot_stack ? (void *)((u64)boot_stack + TASK_KERNEL_STACK_SIZE)
              : NULL;
}
