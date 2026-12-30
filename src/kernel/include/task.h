/*
 * task.h — execution contexts.
 *
 * A task is one schedulable thread of execution. The distinction from a
 * "process" is purely bookkeeping: a process is a task plus the address space
 * and file table that its thread group shares. Keeping them as one structure
 * with a refcount on `mm` is what lets CLONE_VM threads share an address space
 * without a second object to keep in sync.
 *
 * Context layout
 * --------------
 * The saved-register block is built by sched/task code and consumed by
 * context.S. The exact contract, which both sides must agree on:
 *
 *     high address
 *     +-------------------------+
 * r15| r15                     |
 *     +-------------------------+
 * r14| r14                     |
 *     +-------------------------+
 * r13| r13                     |
 *     +-------------------------+
 * r12| r12                     |
 *     +-------------------------+
 * rbx| rbx                     |
 *     +-------------------------+
 * rbp| rbp                     |
 *     +-------------------------+
 * rip| return address          |  <- consumed by `ret` in context_switch
 *     +-------------------------+
 *     | (callee frames grow down)|
 *     v
 *     low address
 *
 * The frame is therefore 56 bytes with the return address at offset 48, and
 * the address handed to context_switch() points at the r15 slot. The frame
 * base must be 16-byte aligned, so that the stack is 8 mod 16 after the `ret`,
 * which is what the SysV ABI requires at function entry.
 */
#ifndef TASK_H
#define TASK_H

/*
 * The include order below is deliberate. stdbool and io.h come first because
 * several kernel headers in this tree rely on their includers having provided
 * them, and the load-bearing one is the vmm.h repair at the bottom.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <boot.h>
#include <list.h>
#include <percpu.h>
#include <spinlock.h>
#include <uapi/sysinfo.h>
#include <uapi/signal.h>

/*
 * vmm.h's struct vma carries a file offset. Defining the two POSIX scalar types
 * here puts them in the kernel's one canonical place rather than in each .c
 * file.
 */
typedef s64 ssize_t;
typedef s64 off_t;

#include <vmm.h>

/* ------------------------------------------------------- refcounting -------- */

/*
 * A reference count. The counter is the last word of the object it protects in
 * practice here, so the release path decrements and frees in one step.
 */
typedef struct {
    volatile s32 count;
} refcount_t;

#define REFCOUNT_INIT(n) { (n) }

static inline void refcount_set(refcount_t *r, s32 n)
{
    __atomic_store_n(&r->count, n, __ATOMIC_RELAXED);
}

static inline void refcount_inc(refcount_t *r)
{
    __atomic_add_fetch(&r->count, 1, __ATOMIC_RELAXED);
}

/* Decrement and report whether the object is now unreferenced. */
static inline bool refcount_dec_and_test(refcount_t *r)
{
    return __atomic_sub_fetch(&r->count, 1, __ATOMIC_ACQ_REL) == 0;
}

static inline s32 refcount_read(const refcount_t *r)
{
    return __atomic_load_n(&r->count, __ATOMIC_ACQUIRE);
}

/* ------------------------------------------------------------ states -------- */

typedef enum {
    TASK_NEW = 0,      /* built, not yet on any run queue */
    TASK_RUNNABLE,     /* on a run queue, waiting for the CPU */
    TASK_RUNNING,      /* the task on this CPU right now */
    TASK_BLOCKED,      /* sleeping on a timer, I/O, or a child */
    TASK_STOPPED,      /* stopped by SIGSTOP/TSTP/TTIN/TTOU; SIGCONT resumes */
    TASK_ZOMBIE,       /* exited, exit status not yet reaped */
    TASK_DEAD,         /* reaped or detached; the object is on its way out */
} task_state_t;

/* -------------------------------------------------------- credentials ------ */

/* Capability bits. Only the ones this subsystem checks are defined; the mask is
 * u64 so the security subsystem can extend it without an ABI change. */
#define CAP_SYS_NICE    (1ULL << 23)   /* sched_setscheduler, affinity */
#define CAP_SYS_ADMIN   (1ULL << 21)
#define CAP_DAC_OVERRIDE (1ULL << 1)

struct cred {
    u32 uid;
    u32 gid;
    u64 caps;
};

/* ------------------------------------------------------------- cpumask ------ */

/*
 * CPU affinity mask: one bit per CPU, four words to cover MAX_CPUS. A bitmap
 * rather than a single word because the bound is 256, and a bitmap rather than
 * an array of bools because a wakeup has to test membership on the scheduling
 * path where a load and a bit test are cheaper than a branch.
 */
typedef struct {
    u64 bits[(MAX_CPUS + 63) / 64];
} cpumask_t;

#define CPU_MASK_BITS  ((u32)(sizeof(cpumask_t) * 8))

static inline void cpumask_clear(cpumask_t *m)
{
    for (u32 i = 0; i < ARRAY_SIZE(m->bits); i++)
        m->bits[i] = 0;
}

static inline void cpumask_setall(cpumask_t *m)
{
    for (u32 i = 0; i < ARRAY_SIZE(m->bits); i++)
        m->bits[i] = ~0ULL;
}

static inline void cpumask_set(cpumask_t *m, u32 cpu)
{
    if (cpu < CPU_MASK_BITS)
        m->bits[cpu / 64] |= 1ULL << (cpu % 64);
}

static inline void cpumask_clear_one(cpumask_t *m, u32 cpu)
{
    if (cpu < CPU_MASK_BITS)
        m->bits[cpu / 64] &= ~(1ULL << (cpu % 64));
}

static inline bool cpumask_test(const cpumask_t *m, u32 cpu)
{
    if (cpu >= CPU_MASK_BITS)
        return false;
    return (m->bits[cpu / 64] & (1ULL << (cpu % 64))) != 0;
}

static inline bool cpumask_empty(const cpumask_t *m)
{
    for (u32 i = 0; i < ARRAY_SIZE(m->bits); i++)
        if (m->bits[i])
            return false;
    return true;
}

static inline void cpumask_copy(cpumask_t *dst, const cpumask_t *src)
{
    for (u32 i = 0; i < ARRAY_SIZE(src->bits); i++)
        dst->bits[i] = src->bits[i];
}

/* The saved-register block described at the top of this file. Declared here
 * because sched.c and task.c build it and context.S consumes it; the offsets
 * are the ABI between the two, so a change here is a change to context.S. */
struct context {
    u64 r15;
    u64 r14;
    u64 r13;
    u64 r12;
    u64 rbx;
    u64 rbp;
    u64 rip;      /* consumed by the `ret` at the end of context_switch */
};

STATIC_ASSERT(offsetof(struct context, rip) == 48,
          "context frame layout must match context.S");

/* ------------------------------------------------------------ the task ------ */
/* Kernel stack size. Large enough for the deepest path in the kernel (a syscall
 * frame plus the VMM's fault path plus a bounce buffer), and every one of those
 * frames is bounded, so a bigger stack only delays the guard-page detection of
 * an overflow rather than preventing it. */
#define TASK_KERNEL_STACK_SIZE  (32u * 1024u)
#define TASK_COMM_LEN          16
#define TASK_MAX_FDS           256

/*
 * A descriptor table is shared only by tasks created with CLONE_FILES.
 * The lock protects both the pointer array and per-descriptor flags; file
 * references are acquired before dropping it so fd_get() cannot race the
 * final close of a slot.
 */
struct fd_table {
    spinlock_t lock;
    refcount_t refs;
    struct file *files[TASK_MAX_FDS];
    u8 flags[TASK_MAX_FDS];
};

/* Size of the x87/SSE save area. FXSAVE writes 512 bytes; the rest of the
 * allocation leaves room for a future XSAVE-format area without changing the
 * allocator call. */
#define TASK_FPU_STATE_SIZE    4160u

/*
 * The user register state a forked child resumes with.
 *
 * RIP/RSP/RFLAGS are the syscall return site. The six callee-saved registers
 * are part of the resume contract too: the child re-enters the parent's C
 * code immediately after the `fork()` call, and that code is entitled to keep
 * its loop indices, frame pointer and other locals in rbx/rbp/r12-r15 across
 * the call. The syscall entry path saves them on the kernel stack (see
 * syscall_entry.S); a child that started with kernel residue in them indexed
 * arrays with garbage and faulted before it could exec.
 */
struct fork_regs {
    u64 rip;
    u64 rsp;
    u64 rflags;
    /* Callee-saved: the compiled code that resumes relies on these. */
    u64 r15;
    u64 r14;
    u64 r13;
    u64 r12;
    u64 rbx;
    u64 rbp;
    /* The syscall ABI preserves these too (only rcx/r11 are clobbered by the
     * instruction), so a child must observe the parent's values, not zeros. */
    u64 rdi;
    u64 rsi;
    u64 rdx;
    u64 r10;
    u64 r8;
    u64 r9;
    u64 rcx;
    u64 r11;
};

/* ret_to_user_regs (interrupt_entry.S) loads these by fixed offset; the
 * asserts keep the two definitions from drifting apart. */
STATIC_ASSERT(offsetof(struct fork_regs, rip) == 0, "fork_regs.rip offset");
STATIC_ASSERT(offsetof(struct fork_regs, rsp) == 8, "fork_regs.rsp offset");
STATIC_ASSERT(offsetof(struct fork_regs, rflags) == 16, "fork_regs.rflags offset");
STATIC_ASSERT(offsetof(struct fork_regs, r15) == 24, "fork_regs.r15 offset");
STATIC_ASSERT(offsetof(struct fork_regs, rbp) == 64, "fork_regs.rbp offset");
STATIC_ASSERT(offsetof(struct fork_regs, rdi) == 72, "fork_regs.rdi offset");
STATIC_ASSERT(offsetof(struct fork_regs, r11) == 128, "fork_regs.r11 offset");

struct sig_resume {
    bool valid;
    u64 rax, rdi, rsi, rdx, rcx, r8, r9, r10, r11, rip, rflags, rsp;
};

struct pipe;
struct vfs_dentry;

struct task {
    /* --- identity ------------------------------------------------------- */
    u32 pid;
    u32 tid;
    u32 tgid;
    u32 ppid;
    u32 pgid;
    u32 sid;
    char comm[TASK_COMM_LEN];
    /* Current working directory, canonical path. task_alloc sets "/"; fork
     * inherits it; execve keeps it. No lock: written by chdir on this task,
     * read by getcwd on this task. */
    char cwd[256];
    /* Resolved cwd for the VFS layer (ref held), or NULL to use the root.
     * Kept in sync with cwd[] by chdir; fork inherits the same dentry. */
    struct vfs_dentry *cwd_dentry;

    /* --- lifecycle ------------------------------------------------------ */
    task_state_t state;
    int exit_code;
    bool detached;        /* removed from every run queue for good */
    bool reaped;          /* parent has collected the exit status */
    bool group_exit_pending; /* detached sibling awaiting deferred teardown */
    struct address_space *mm;
    refcount_t refs;
    u64 clear_child_tid;

    /* --- run queue membership ------------------------------------------- */
    struct list_head rq_node;
    u32 rq_cpu;           /* CPU whose run queue holds this task */
    bool on_rq;           /* sitting on a per-CPU run queue */
    bool in_global;       /* sitting on the global migration list */

    /* --- scheduling ------------------------------------------------------ */
    u32 policy;
    s32 nice;
    u32 rt_priority;
    u64 rt_slice;         /* ticks of RT slice left before a RR rotation */
    u8 mlfq_level;        /* 0 = highest */
    u8 io_boost;          /* one I/O boost already taken, prevents cascades */
    u8 rt_throttled;      /* RT bandwidth exhausted for this period */
    u64 vruntime;         /* nanoseconds of CPU, monotonic per level */
    u64 exec_budget;      /* ticks left in the current MLFQ slice */
    u64 deadline_ns;      /* SCHED_DEADLINE: relative deadline */
    u64 period_ns;        /* SCHED_DEADLINE: period */
    u64 rt_runtime;       /* SCHED_DEADLINE: CPU budget per period */
    u64 rt_consumed;      /* consumed out of rt_runtime this period */
    u64 rt_period_start;  /* tick the current period began at */
    u64 abs_deadline;     /* absolute tick deadline, EDF ordering key */
    u64 affinity_mask;    /* 1 << cpu when pinned, 0 when unpinned */
    cpumask_t cpumask;
    u64 last_run;         /* tick it last started running */
    u64 total_ticks;      /* lifetime CPU ticks */
    u64 wait_ticks;       /* ticks spent runnable-but-not-running (aging) */
    bool cpu_accounted;   /* charged to a per-CPU accounting bucket */

    /* --- execution context ---------------------------------------------- */
    void *kernel_stack;
    u64 context_rsp;      /* points at the r15 slot of struct context */
    u64 *fpu_state;       /* 64-byte aligned FXSAVE area */
    bool fpu_dirty;       /* x87/SSE state must be saved on switch-out */

    /*
     * Whether this task is currently sitting in a syscall frame it may
     * return to user mode from.
     *
     * This is per-task, not per-CPU, and that is the whole point. A task
     * that exits abandons the frame it is in — sys_exit() never returns —
     * and the per-CPU slot was left holding that "abandoned" state. The
     * next task to run then inherited it, and the first syscall it tried
     * to return from was judged abandoned, which is a panic describing
     * the wrong task: the parent blocked in wait4() reaped its child,
     * returned cleanly, and was killed by the child's exit bookkeeping.
     *
     * The value is saved and restored across a context switch, so the
     * per-CPU slot always describes the task that is actually running.
     */
    bool in_syscall_frame;

    /*
     * The task's FS base, and the only reason MSR_FS_BASE is not simply a
     * per-CPU constant.
     *
     * MSR_FS_BASE is a per-CPU register, and a thread pointer is per-task
     * state: arch_prctl writes the register for whoever is running now, and
     * every %fs-relative access the task makes is relative to it. So the
     * value has to travel with the task across a switch, exactly as CR3 and
     * the FPU image do — see sched_switch_frame(), which is where that save
     * and restore belongs and where the FS pair has to sit alongside the
     * other two.
     *
     * Zero for a kernel thread and for a user task that has not installed a
     * thread pointer, which is the state every process is in before its
     * startup code runs. Nothing in the kernel addresses memory through
     * %fs — per-CPU state is %gs, read through the hidden GS base — so a
     * task's FS base pointing into user space is inert while the task is
     * running in the kernel.
     */
    u64 fs_base;

    /* --- kernel thread entry -------------------------------------------- */
    void (*thread_fn)(void *);
    void *thread_arg;

    /* --- files ------------------------------------------------------------ */
    struct fd_table *fdtable;
    /* One active blocking pipe operation per task. */
    spinlock_t pipe_wait_lock;
    struct list_head pipe_wait_node;
    struct pipe *pipe_wait_pipe;
    u8 pipe_wait_kind;
    struct cred cred;
    /* Resource limits, indexed by RLIMIT_*. Stored per task and inherited by
     * fork/clone. Reported and validated; not enforced yet. */
    struct rlimit rlim[RLIMIT_NLIMITS];

    /* Signal state. Dispositions and the blocked set are inherited by fork;
     * the pending set is not. */
    struct kernel_sigaction sig_actions[NSIG];
    u64 sig_mask;
    u64 sig_pending;
    /* Last sender identity per signal, for SA_SIGINFO si_pid/si_uid. Zeroed
     * by task_alloc and not inherited. Guarded like sig_pending (atomic). */
    u32 sig_sender_pid[NSIG];
    u32 sig_sender_uid[NSIG];
    /* Queued real-time signals. Real-time signals (SIGRTMIN..SIGRTMAX) are
     * queued, unlike standard signals which coalesce to one pending bit; the
     * entry carries the siginfo (si_value) to deliver. sig_pending still says
     * "at least one is pending" for wakeup. Bounded FIFO: when full,
     * rt_sigqueueinfo returns EAGAIN (Linux behaviour). */
#define SIGRT_QUEUE_MAX 16
    struct sigrt_entry {
        int sig;
        struct siginfo_t info;
    } sigrt_queue[SIGRT_QUEUE_MAX];
    u16 sigrt_head;
    u16 sigrt_tail;
    u16 sigrt_count;
    /* Alternate signal stack (sigaltstack). Zeroed by task_alloc: the default
     * is "no alternate stack". SS_ONSTACK in ss_flags records that the task is
     * currently executing a handler on it. */
    u64 ss_sp;
    u64 ss_size;
    u32 ss_flags;
    /* Signal that ended the process, or 0. wait4 reports it as a signal death. */
    int term_signal;
    /* Stop/continue state for job control. stop_signal is the signal that
     * stopped the task (wait4's WIFSTOPPED status); stop_reported is set once
     * wait4(WUNTRACED) has reported the stop, and continue_pending announces
     * a SIGCONT that WCONTINUED has not yet reported. task_alloc zeroes all
     * three. */
    int stop_signal;
    bool stop_reported;
    bool continue_pending;
    /* A redirect recorded by signal delivery on an interrupt exit. The exit
     * path copies it into the CPU-saved frame; dispatch never writes the frame. */
    struct sig_resume sig_resume;

    /* --- process relationships ------------------------------------------- */
    struct list_head sibling;   /* on the parent's children list */
    struct list_head children;  /* head of this task's children */
    struct task *parent;
    void *mm_private;

    /* Where a user task starts. The kernel trampoline reads these and
     * iretq's into ring 3; a kernel task ignores them. A task created by
     * fork inherits the parent's saved user registers here, so it resumes
     * at the same instruction with RAX = 0. */
    u64 user_rip;
    u64 user_rsp;
    u64 user_rflags;
    /* Callee-saved user registers to restore on a resumed (forked) child.
     * A fresh process ignores these; only fork_child_start consumes them. */
    struct fork_regs user_fork_regs;

    /* --- sleeping and waiting --------------------------------------------- */
    struct list_head sleep_node;  /* on a per-CPU sleep list */
    bool sleeping;
    u32 sleep_cpu;                /* owner of sleep_node while sleeping */
    u64 wake_tick;                /* tick the sleeper becomes runnable */
    struct list_head futex_node;  /* on the global futex wait list */
    struct address_space *futex_mm;
    u64 futex_address;
    bool futex_waiting;
    struct task *waiter;          /* task blocked on this one changing state */
    struct list_head all_node;    /* on the global task list */
    struct list_head retire_node; /* waiting for post-switch final put */
};

STATIC_ASSERT(sizeof(cpumask_t) == 32, "cpumask must cover MAX_CPUS in 4 words");

/* --------------------------------------------------------------- API -------- */

/* Allocate a zeroed task with a kernel stack, an FPU save area, and a fd
 * table. No address space: kernel threads pass mm == NULL. */
struct task *task_alloc(const char *name, struct address_space *mm);

/* A task whose first entry is a C function running on its own kernel stack. */
struct task *task_create_kernel(void (*fn)(void *), void *arg, const char *name);

/* Set the process-level identity fields from a parent (fork/exec path). */
void task_inherit(struct task *child, struct task *parent);

/* Set every resource limit to its default. Called once from task_alloc(). */
void task_rlimit_defaults(struct task *t);

/* Give a task the full complement of MLFQ quantum for its level. */
void task_reset_budget(struct task *t);

/*
 * Move a task's thread pointer between the task and MSR_FS_BASE.
 *
 * Both halves belong on the per-task side of a context switch, beside the CR3
 * and FPU handling in sched_switch_frame(); the load is also what a transition
 * into ring 3 needs, which is why it is a function rather than a bare WRMSR
 * living in whichever entry stub happened to need it. `t == NULL` is a no-op,
 * so the entry path can call it unconditionally before the scheduler exists.
 */
void task_load_fs_base(struct task *t);
void task_save_fs_base(struct task *t);

/*
 * task_load_fs_current() — the same load, for the task on this CPU.
 *
 * This exists because ret_to_user() cannot supply a task pointer from
 * assembly: it has no way to hold current_task()'s return value across a
 * second call without spilling, and it has already consumed RDI/RSI/RDX as its
 * own arguments. The whole change the ring-3 return path needs is therefore
 * one instruction -- `call task_load_fs_current` before the iretq in
 * ret_to_user -- and this is the function it names.
 *
 * It is required for every forked child, not only for a process's first entry:
 * fork resumes the child at the parent's syscall return site and never re-runs
 * the C startup that would otherwise install the thread pointer.
 */
void task_load_fs_current(void);

/* The task running on this CPU, or NULL before the scheduler starts. */
struct task *current_task(void);

/*
 * Lookups over the global task list. Both take the list lock internally and
 * return a referenced task; the caller must release it with task_put().
 */
struct task *task_find_by_pid(u32 pid);
struct task *task_find_by_tid(u32 tid);

/* Iterate the global task list. The callback must not sleep. */
void task_for_each(int (*fn)(struct task *, void *), void *arg);

/* Reparent a task's children while task_all_lock is held. Returns true if a
 * zombie child was moved and the new parent may need waking after unlock. */
bool task_reparent_children_locked(struct task *old_parent,
                                  struct task *new_parent);

/*
 * The global task list and its lock. Exposed because parent/child links are
 * spliced on the same list: a child's membership in the global list and in its
 * parent's children list have to be ordered against each other, and two locks
 * would mean two orders to get right.
 */
extern struct list_head task_all_list;
extern spinlock_t task_all_lock;

/* Change state and record the wait time used by the aging pass. */
void task_set_state(struct task *t, task_state_t state);

/* Drop a reference; the last one frees the task's resources. */
void task_put(struct task *t);
void task_get(struct task *t);

/* Terminate the calling task. Never returns. */
__noreturn void task_exit_current(int code);

/* Release everything a dead task owns (fds, mm, kernel stack) and drop it from
 * every list. Safe to call on a task that never ran. */
void task_release_resources(struct task *t);

/* The per-CPU bootstrap kernel stack, used before any task exists. */
void *task_bootstrap_stack_top(void);

/* ------------------------------------------------------- context.S ----------- */

/*
 * void context_switch(u64 *save_rsp, u64 new_rsp)
 *
 * Saves rbp/rbx/r12-r15 below the current RSP and stores the resulting RSP at
 * *save_rsp; loads new_rsp and restores from it, ending in a `ret` that takes
 * its target from the word at new_rsp + 48.
 *
 * void context_restore(u64 rsp)
 *
 * The restore half on its own, for entering a task that has never been
 * descheduled. Does not save anything, so the caller must not return.
 */
void context_switch(u64 *save_rsp, u64 new_rsp)
    __attribute__((returns_twice));
__noreturn void context_restore(u64 rsp);

/*
 * FXSAVE / FXRSTOR. The kernel is built with -mno-sse -mno-80387, so these
 * cannot be written in C: the compiler would never emit the instructions and
 * would not preserve the state area. Note that neither instruction checks
 * CR0.TS, so no #NM can escape from here.
 */
void fpu_save(void *state);
void fpu_restore(const void *state);

/* RDTSC, lightly ordered. Callers that need a serialising read use
 * cpu_serialize() from io.h around it. */
u64 tsc_read(void);

/* The instruction pointer every task is born with, used as the saved `ret`
 * target so the first switch lands in C with a well-formed frame. */
__noreturn void task_trampoline(void);

#endif /* TASK_H */
