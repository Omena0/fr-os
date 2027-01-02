/*
 * pipe.c - pipe(2).
 */
#include <pipe.h>
#include <process.h>
#include <syscall.h>
#include <task.h>
#include <vfs.h>
#include <vmm.h>
#include <uapi/errno.h>
#include "syscalls.h"

static long do_pipe(u64 upair, u32 flags)
{
    u32 fd_flags = flags & O_CLOEXEC ? FD_CLOEXEC : 0;
    struct task *t = current_task();
    struct file *ends[2];
    int pair[2];
    long rc;

    if (flags & ~(u32)(O_CLOEXEC | O_NONBLOCK))
        return -EINVAL;
    if (!user_range_ok(t->mm, upair, sizeof(pair)))
        return -EFAULT;
    rc = pipe_create(flags & O_NONBLOCK, ends);
    if (rc < 0)
        return rc;

    pair[0] = fd_install(t, ends[0], fd_flags);
    if (pair[0] < 0) {
        file_put(ends[0]);
        file_put(ends[1]);
        return pair[0];
    }
    pair[1] = fd_install(t, ends[1], fd_flags);
    if (pair[1] < 0) {
        file_put(ends[1]);
        fd_close(t, pair[0]);
        return pair[1];
    }
    if (copy_to_user(upair, pair, sizeof(pair)) < 0) {
        fd_close(t, pair[0]);
        fd_close(t, pair[1]);
        return -EFAULT;
    }
    return 0;
}

long sc_pipe(struct syscall_regs *r)
{
    return do_pipe(arg0(r), 0);
}

long sc_pipe2(struct syscall_regs *r)
{
    return do_pipe(arg0(r), (u32)arg1(r));
}
