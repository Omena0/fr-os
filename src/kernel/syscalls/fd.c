/*
 * fd.c - descriptors.
 */
#include <types.h>
#include <process.h>
#include <syscall.h>
#include "syscalls.h"

long sc_close(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);

    return fd_close(t, fd);
}

long sc_dup(struct syscall_regs *r)
{
    struct task *t = caller();

    return fd_dup_min(t, (int)(s32)arg0(r), 0, false);
}

long sc_dup3(struct syscall_regs *r)
{
    struct task *t = caller();
    int oldfd = (int)(s32)arg0(r);
    int newfd = (int)(s32)arg1(r);
    u64 flags = arg2(r);

    if (flags & ~(u64)O_CLOEXEC)
        return -EINVAL;
    return fd_dup_to(t, oldfd, newfd, (flags & O_CLOEXEC) != 0);
}

long sc_fcntl(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    int cmd = (int)(s32)arg1(r);
    long arg = (long)(s32)arg2(r);
    struct file *f;
    long rc;

    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC) {
        if (arg < 0 || arg >= TASK_MAX_FDS)
            return -EINVAL;
        return fd_dup_min(t, fd, (int)arg, cmd == F_DUPFD_CLOEXEC);
    }

    if (cmd == F_GETFD || cmd == F_SETFD) {
        u8 flags;
        if (cmd == F_GETFD) {
            rc = fd_get_flags(t, fd, &flags);
            return rc < 0 ? rc : (flags & FD_CLOEXEC);
        }
        rc = fd_get_flags(t, fd, &flags);
        if (rc < 0)
            return rc;
        flags = (u8)((flags & ~FD_CLOEXEC) | ((u8)arg & FD_CLOEXEC));
        return fd_set_flags(t, fd, flags);
    }

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;

    switch (cmd) {
    case F_GETFL:
        rc = (long)__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE);
        break;
    case F_SETFL: {
        const u32 settable = O_NONBLOCK | O_APPEND;
        u32 old_flags = __atomic_load_n(&f->f_flags, __ATOMIC_RELAXED);
        u32 new_flags;

        do {
            new_flags = (old_flags & ~settable) | ((u32)arg & settable);
        } while (!__atomic_compare_exchange_n(&f->f_flags, &old_flags,
                         new_flags, false, __ATOMIC_RELEASE,
                         __ATOMIC_RELAXED));
        rc = 0;
        break;
    }
    default:
        rc = -EINVAL;
        break;
    }

    file_put(f);
    return rc;
}

long sc_ioctl(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->ioctl)
        rc = -ENOTTY;
    else
        rc = f->ops->ioctl(f, (unsigned long)arg1(r), (void *)arg2(r));
    file_put(f);
    return rc;
}
