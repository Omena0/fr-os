/*
 * pidfd.c - descriptors for processes. See pidfd.h.
 */
#include <cred.h>
#include <pidfd.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <task.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

static bool has_ended(const struct task *leader)
{
    return __atomic_load_n(&leader->process->live, __ATOMIC_ACQUIRE) == 0;
}

static u32 pidfd_poll_op(struct file *f, struct poll_table *table)
{
    poll_wait(table, &process_ends);
    return has_ended(f->private) ? POLL_READABLE : 0;
}

static int pidfd_release(struct file *f)
{
    task_put(f->private);
    return 0;
}

static const struct file_ops pidfd_ops = {
    .name = "pidfd",
    .poll = pidfd_poll_op,
    .release = pidfd_release,
};

long pidfd_create(struct task *leader, u32 flags)
{
    task_get(leader);
    return fd_create(&pidfd_ops, leader, O_RDWR | O_CLOEXEC | flags);
}

struct task *pidfd_task(const struct file *f)
{
    return f->ops == &pidfd_ops ? f->private : NULL;
}

long sc_pidfd_open(struct syscall_regs *r)
{
    s32 pid = (s32)arg0(r);
    struct task *t;
    long rc;

    if (pid <= 0 || (arg1(r) & ~(u64)PIDFD_NONBLOCK))
        return -EINVAL;
    t = task_find_by_pid((u32)pid);
    if (!t)
        return -ESRCH;
    /* Only whole processes. */
    rc = t->pid == t->tgid ? pidfd_create(t, (u32)arg1(r)) : -EINVAL;
    task_put(t);
    return rc;
}

/* The file of a pidfd, with a reference, or NULL and an error. */
static struct file *pidfd_get(int fd, long *error)
{
    struct file *f = fd_get(current_task(), fd);

    if (f && pidfd_task(f))
        return f;
    *error = -EBADF;
    file_put(f);
    return NULL;
}

/* pidfd_send_signal(pidfd, sig, info, flags): with an `info`, as rt_sigqueueinfo(2), and
 * otherwise as kill(2). */
long sc_pidfd_send_signal(struct syscall_regs *r)
{
    struct file *f;
    long rc;

    if (arg3(r))
        return -EINVAL;
    f = pidfd_get((s32)arg0(r), &rc);
    if (!f)
        return rc;
    rc = signal_send_checked(pidfd_task(f), (s64)(s32)arg1(r), arg2(r));
    file_put(f);
    return rc;
}

/* pidfd_getfd(pidfd, fd, flags): a descriptor for what that one of the process is for. */
long sc_pidfd_getfd(struct syscall_regs *r)
{
    struct file *f, *wanted = NULL;
    struct task *t;
    long rc;

    if (arg2(r))
        return -EINVAL;
    f = pidfd_get((s32)arg0(r), &rc);
    if (!f)
        return rc;
    t = pidfd_task(f);
    if (has_ended(t))
        rc = -ESRCH;
    else if (!cred_may_inspect(t))
        rc = -EPERM;
    else if (!(wanted = fd_get_of(t, (s32)arg1(r))))
        rc = -EBADF;
    else
        rc = fd_install(current_task(), wanted, FD_CLOEXEC);
    if (rc < 0)
        file_put(wanted);
    file_put(f);
    return rc;
}
