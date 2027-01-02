/*
 * process.c - processes, threads and what they are known by.
 */
#include <cmdline.h>
#include <types.h>
#include <cred.h>
#include <kstring.h>
#include <process.h>
#include <syscall.h>
#include "syscalls.h"

/* ======================================================================= */

__noreturn long sc_exit(struct syscall_regs *r)
{
    sys_exit((int)(s32)arg0(r));
    __builtin_unreachable();
}

__noreturn long sc_exit_group(struct syscall_regs *r)
{
    sys_exit_group((int)(s32)arg0(r));
    __builtin_unreachable();
}

long sc_getpid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->tgid : 0;
}

long sc_getppid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->ppid : 0;
}

long sc_gettid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->tid : 0;
}

long sc_set_tid_address(struct syscall_regs *r)
{
    struct task *t = caller();
    u64 address = arg0(r);

    if (!t || !t->mm)
        return -ESRCH;
    if (address && user_write_range_prepare(t->mm, address, sizeof(u32)) < 0)
        return -EFAULT;
    t->clear_child_tid = address;
    return (long)t->tid;
}

static void fork_regs_from_frame(struct fork_regs *fr,
                                 const struct syscall_regs *r)
{
    fr->rip = r->rip;
    fr->rsp = r->rsp;
    fr->rflags = r->rflags;
    fr->r15 = r->r15;
    fr->r14 = r->r14;
    fr->r13 = r->r13;
    fr->r12 = r->r12;
    fr->rbx = r->rbx;
    fr->rbp = r->rbp;
    fr->rdi = r->rdi;
    fr->rsi = r->rsi;
    fr->rdx = r->rdx;
    fr->r10 = r->r10;
    fr->r8 = r->r8;
    fr->r9 = r->r9;
    fr->rcx = r->rcx;
    fr->r11 = r->r11;
}

long sc_fork(struct syscall_regs *r)
{
    /*
     * The child resumes at the instruction after the syscall, which is only
     * knowable from the register frame the entry path built. A fresh child has
     * no frame of its own, so the whole register state travels along;
     * it must re-enter the parent's compiled code with the parent's
     * callee-saved registers intact.
     */
    struct fork_regs fr;
    fork_regs_from_frame(&fr, r);
    return process_clone(&(struct clone_request){ .exit_signal = SIGCHLD }, &fr);
}

long sc_execve(struct syscall_regs *r)
{
    char *path;
    long rc = path_from_user(arg0(r), &path);

    if (rc < 0)
        return rc;
    rc = process_exec(path, arg1(r), arg2(r));
    path_free(path);
    if (rc < 0)
        return rc;
    process_enter_image();
}

long sc_wait4(struct syscall_regs *r)
{
    return sys_wait4((s64)arg0(r), arg1(r), arg2(r), arg3(r));
}

long sc_getrusage(struct syscall_regs *r)
{
    return sys_getrusage((s64)(s32)arg0(r), arg1(r));
}

long sc_waitid(struct syscall_regs *r)
{
    return sys_waitid((s64)(s32)arg0(r), (s64)(s32)arg1(r), arg2(r),
                      (u64)(u32)arg3(r));
}

/* clone(flags, stack, parent_tid, child_tid, tls) */
long sc_clone(struct syscall_regs *r)
{
    /* Only the low half counts, as in Linux, so the flags of clone3 alone are not here. */
    struct clone_request rq = {
        .flags = (u32)arg0(r) & ~(u32)CSIGNAL,
        .exit_signal = (int)(arg0(r) & CSIGNAL),
        .stack = arg1(r),
        .parent_tid = arg2(r),
        .child_tid = arg3(r),
        .tls = arg4(r),
    };
    struct fork_regs fr;

    if (rq.flags & CLONE_PIDFD) {
        if (rq.flags & (CLONE_PARENT_SETTID | CLONE_DETACHED))
            return -EINVAL;
        rq.pidfd = rq.parent_tid;
    }
    fork_regs_from_frame(&fr, r);
    return process_clone(&rq, &fr);
}

/* A struct of a program that is older or newer than this kernel. What the kernel does not know
 * has to be 0. */
static long clone_args_from_user(u64 from, u64 size, struct clone_args *args)
{
    u8 more;

    if (size < CLONE_ARGS_SIZE_VER0)
        return -EINVAL;
    if (size > PAGE_SIZE)
        return -E2BIG;
    *args = (struct clone_args){ 0 };
    if (copy_from_user(args, from, MIN(size, sizeof(*args))) < 0)
        return -EFAULT;
    for (u64 at = sizeof(*args); at < size; at++) {
        if (copy_from_user(&more, from + at, 1) < 0)
            return -EFAULT;
        if (more)
            return -E2BIG;
    }
    return 0;
}

long sc_clone3(struct syscall_regs *r)
{
    struct clone_request rq;
    struct clone_args args;
    struct fork_regs fr;
    long rc = clone_args_from_user(arg0(r), arg1(r), &args);

    if (rc < 0)
        return rc;
    if ((args.flags & (CSIGNAL | CLONE_DETACHED)) || args.exit_signal >= NSIG ||
        ((args.flags & CLONE_THREAD) && args.exit_signal) || !args.stack != !args.stack_size ||
        args.stack + args.stack_size < args.stack || args.set_tid || args.set_tid_size ||
        args.cgroup)
        return -EINVAL;
    rq = (struct clone_request){
        .flags = args.flags,
        .exit_signal = (int)args.exit_signal,
        .stack = args.stack + args.stack_size,
        .parent_tid = args.parent_tid,
        .child_tid = args.child_tid,
        .pidfd = args.pidfd,
        .tls = args.tls,
    };
    fork_regs_from_frame(&fr, r);
    return process_clone(&rq, &fr);
}

long sc_thread_create(struct syscall_regs *r)
{
    struct clone_request rq = {
        .flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                 CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID,
        .start = arg0(r),
        .argument = arg1(r),
        .stack = arg2(r),
        .tls = arg3(r),
        .parent_tid = arg4(r),
        .child_tid = arg5(r),
    };
    struct fork_regs fr;

    if (!rq.start)
        return -EFAULT;
    fork_regs_from_frame(&fr, r);
    return process_clone(&rq, &fr);
}

long sc_getpgid(struct syscall_regs *r)
{
    struct task *me = caller();
    u32 pid = (u32)arg0(r);
    struct task *t;
    long pgid;

    if (pid == 0)
        return (long)me->pgid;
    t = task_find_by_pid(pid);
    if (!t)
        return -ESRCH;
    pgid = (long)__atomic_load_n(&t->pgid, __ATOMIC_RELAXED);
    task_put(t);
    return pgid;
}

/* Every thread has a copy of the process's group and session. */
static void set_ids_locked(const struct sig_process *p, u32 pgid, u32 sid)
{
    struct task *t;

    list_for_each_entry(t, &task_all_list, all_node) {
        if (t->process == p) {
            t->pgid = pgid;
            t->sid = sid;
        }
    }
}

/* Whether the group has a member in the session. */
static bool group_in_session_locked(u32 pgid, u32 sid)
{
    struct task *t;

    list_for_each_entry(t, &task_all_list, all_node)
        if (t->pgid == pgid && t->sid == sid && !t->reaped)
            return true;
    return false;
}

/* A process may move itself and its children, to a new group or to one that is
 * already in its session. */
long sc_setpgid(struct syscall_regs *r)
{
    struct task *me = caller();
    s32 pid = (s32)arg0(r);
    s32 pgid = (s32)arg1(r);
    struct task *t;
    long rc = 0;
    u64 flags;

    if (pid < 0 || pgid < 0)
        return -EINVAL;
    if (pid == 0)
        pid = (s32)me->tgid;
    if (pgid == 0)
        pgid = pid;
    t = task_find_by_pid((u32)pid);
    if (!t)
        return -ESRCH;

    flags = spinlock_irqsave(&task_all_lock);
    if (t->pid != t->tgid || t->reaped ||
        (t->process != me->process &&
         (!t->parent || t->parent->process != me->process)))
        rc = -ESRCH;
    else if (t->sid != me->sid || t->sid == t->pid ||
             (pgid != pid && !group_in_session_locked((u32)pgid, me->sid)))
        rc = -EPERM;
    else
        set_ids_locked(t->process, (u32)pgid, t->sid);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    task_put(t);
    return rc;
}

long sc_setsid(struct syscall_regs *r)
{
    struct task *me = caller();
    u64 flags = spinlock_irqsave(&task_all_lock);
    long rc = -EPERM;

    UNUSED(r);
    /* Not while a group has the id that the new one would get. */
    if (!group_in_session_locked(me->tgid, me->sid)) {
        set_ids_locked(me->process, me->tgid, me->tgid);
        rc = (long)me->sid;
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return rc;
}

long sc_getsid(struct syscall_regs *r)
{
    u32 pid = (u32)arg0(r);
    struct task *t;
    long sid;

    if (!pid)
        return (long)caller()->sid;
    t = task_find_by_pid(pid);
    if (!t)
        return -ESRCH;
    sid = (long)t->sid;
    task_put(t);
    return sid;
}

long sc_get_init_cmd(struct syscall_regs *r)
{
    u64 buf = arg0(r);
    u64 len = arg1(r);
    const char *cmdline = get_init_cmdline();
    size_t cmd_len = strlen(cmdline);

    if (!buf || !len)
        return -EINVAL;

    if (cmd_len == 0)
        return 0;

    if (cmd_len >= len)
        cmd_len = len - 1;

    if (copy_to_user(buf, cmdline, cmd_len) < 0)
        return -EFAULT;

    if (copy_to_user(buf + cmd_len, "\0", 1) < 0)
        return -EFAULT;

    return (long)cmd_len;
}
