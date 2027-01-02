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

/*
 * Byte offsets of the callee-saved user registers from &struct syscall_regs
 * in the frame built by syscall_entry.S. That file documents the layout:
 * after the struct's 88-byte register area, 8 bytes of padding, then the six
 * callee-saved registers were pushed in reverse, so r15 is nearest the struct.
 * Keep these in step with the push sequence there; the return path pops them
 * in the order r15,r14,r13,r12,rbx,rbp.
 */
#define SC_FRAME_R15_OFF 104
#define SC_FRAME_R14_OFF 112
#define SC_FRAME_R13_OFF 120
#define SC_FRAME_R12_OFF 128
#define SC_FRAME_RBX_OFF 136
#define SC_FRAME_RBP_OFF 144

static void fork_regs_from_frame(struct fork_regs *fr,
                                 const struct syscall_regs *r)
{
    fr->rip = r->rip;
    fr->rsp = r->rsp;
    fr->rflags = r->rflags;
    /* Callee-saved six, saved above struct syscall_regs by the entry path. */
    fr->r15 = ((const u64 *)((const u8 *)r + SC_FRAME_R15_OFF))[0];
    fr->r14 = ((const u64 *)((const u8 *)r + SC_FRAME_R14_OFF))[0];
    fr->r13 = ((const u64 *)((const u8 *)r + SC_FRAME_R13_OFF))[0];
    fr->r12 = ((const u64 *)((const u8 *)r + SC_FRAME_R12_OFF))[0];
    fr->rbx = ((const u64 *)((const u8 *)r + SC_FRAME_RBX_OFF))[0];
    fr->rbp = ((const u64 *)((const u8 *)r + SC_FRAME_RBP_OFF))[0];
    /* The syscall ABI preserves the rest too (only rcx/r11 are clobbered). */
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
     * no frame of its own, so the whole register state travels to sys_fork();
     * it must re-enter the parent's compiled code with the parent's
     * callee-saved registers intact.
     */
    struct fork_regs fr;
    fork_regs_from_frame(&fr, r);
    return sys_fork(&fr);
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

long sc_clone(struct syscall_regs *r)
{
    struct fork_regs fr;
    fork_regs_from_frame(&fr, r);
    return sys_clone(arg0(r), arg1(r), arg2(r), arg3(r), arg4(r),
                     r->rip, r->rsp, r->rflags, &fr);
}

long sc_thread_create(struct syscall_regs *r)
{
    struct fork_regs fr;

    fork_regs_from_frame(&fr, r);
    return sys_thread_create(arg0(r), arg1(r), arg2(r), arg3(r),
                             arg4(r), arg5(r), &fr);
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

long sc_getrlimit(struct syscall_regs *r)
{
    struct task *t = caller();
    int resource = (int)(s32)arg0(r);

    if (arg1(r) == 0)
        return -EFAULT;
    if (resource < 0 || resource >= RLIMIT_NLIMITS)
        return -EINVAL;

    return copy_to_user(arg1(r), &t->rlim[resource], sizeof(struct rlimit)) < 0 ? -EFAULT : 0;
}

long sc_setrlimit(struct syscall_regs *r)
{
    struct task *t = caller();
    int resource = (int)(s32)arg0(r);
    struct rlimit rl;

    if (arg1(r) == 0)
        return -EFAULT;
    if (resource < 0 || resource >= RLIMIT_NLIMITS)
        return -EINVAL;
    if (copy_from_user(&rl, arg1(r), sizeof(rl)) < 0)
        return -EFAULT;
    if (rl.rlim_cur > rl.rlim_max)
        return -EINVAL;
    /* A hard limit can only be lowered; raising it needs privilege. */
    if (rl.rlim_max > t->rlim[resource].rlim_max && !capable(CAP_SYS_RESOURCE))
        return -EPERM;

    t->rlim[resource] = rl;
    return 0;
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
