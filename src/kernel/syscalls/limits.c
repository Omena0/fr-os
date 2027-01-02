/*
 * limits.c - the limits of processes: getrlimit(2), setrlimit(2) and prlimit(2).
 */
#include <cred.h>
#include <limits.h>
#include <mm.h>
#include <process.h>
#include <syscall.h>
#include <task.h>
#include <uapi/errno.h>
#include "syscalls.h"

static long change(struct task *t, int resource, u64 user_new, u64 user_old)
{
    struct rlimit new, old;
    int rc;

    if (resource < 0 || resource >= RLIMIT_NLIMITS)
        return -EINVAL;
    if (user_new && copy_from_user(&new, user_new, sizeof(new)) < 0)
        return -EFAULT;
    if (user_old && user_write_range_prepare(current_mm(), user_old, sizeof(old)) < 0)
        return -EFAULT;
    rc = limits_change(t, resource, user_new ? &new : NULL, &old);
    if (rc == 0 && user_old && copy_to_user(user_old, &old, sizeof(old)) < 0)
        rc = -EFAULT;
    return rc;
}

long sc_getrlimit(struct syscall_regs *r)
{
    return arg1(r) ? change(current_task(), (int)arg0(r), 0, arg1(r)) : -EFAULT;
}

long sc_setrlimit(struct syscall_regs *r)
{
    return arg1(r) ? change(current_task(), (int)arg0(r), arg1(r), 0) : -EFAULT;
}

/* prlimit(pid, resource, new, old) */
long sc_prlimit(struct syscall_regs *r)
{
    s32 pid = (s32)arg0(r);
    struct task *t;
    long rc;

    if (!pid)
        return change(current_task(), (int)arg1(r), arg2(r), arg3(r));
    t = pid > 0 ? task_find_by_pid((u32)pid) : NULL;
    if (!t)
        return -ESRCH;
    rc = cred_may_inspect(t) ? change(t, (int)arg1(r), arg2(r), arg3(r)) : -EPERM;
    task_put(t);
    return rc;
}
