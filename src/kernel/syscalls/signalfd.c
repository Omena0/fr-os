/*
 * signalfd.c - signalfd(2) and sigtimedwait(2): taking signals without a handler.
 *
 * Both take signals that are pending for the calling thread or its process. The
 * program blocks them first, or they are delivered the usual way.
 */
#include <types.h>
#include <kstring.h>
#include <ktime.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <task.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

struct signalfd {
    u64 mask;                   /* the signals to take */
};

static struct signalfd_siginfo to_record(const struct siginfo_t *info)
{
    struct signalfd_siginfo rec = {
        .ssi_signo = (u32)info->si_signo,
        .ssi_errno = info->si_errno,
        .ssi_code = info->si_code,
        .ssi_pid = (u32)info->si_pid,
        .ssi_uid = (u32)info->si_uid,
        .ssi_overrun = (u32)info->si_overrun,
    };

    if (info->si_code == SI_TIMER)
        rec.ssi_tid = (u32)info->si_timerid;
    if (info->si_signo == SIGCHLD && info->si_code > 0) {
        rec.ssi_status = info->si_status;
    } else if (info->si_code > 0 && info->si_code != SI_KERNEL) {
        rec.ssi_addr = (u64)(uintptr_t)info->si_addr;
    } else {
        rec.ssi_int = info->si_value.sival_int;
        rec.ssi_ptr = (u64)info->si_value.sival_ptr;
    }
    return rec;
}

static ssize_t signalfd_try_read(struct file *f, void *buf, size_t count)
{
    struct signalfd *sfd = f->private;
    u64 mask = __atomic_load_n(&sfd->mask, __ATOMIC_ACQUIRE);
    struct signalfd_siginfo rec;
    struct siginfo_t info;
    size_t done = 0;

    while (count - done >= sizeof(rec) && signal_take(mask, &info)) {
        rec = to_record(&info);
        memcpy((u8 *)buf + done, &rec, sizeof(rec));
        done += sizeof(rec);
    }
    return done ? (ssize_t)done : -EAGAIN;
}

static ssize_t signalfd_read_op(struct file *f, void *buf, size_t count)
{
    if (count < sizeof(struct signalfd_siginfo))
        return -EINVAL;
    return file_wait_io(f, &signal_arrivals, signalfd_try_read, buf, count);
}

static u32 signalfd_poll_op(struct file *f, struct poll_table *table)
{
    struct signalfd *sfd = f->private;

    poll_wait(table, &signal_arrivals);
    return signal_pending() & __atomic_load_n(&sfd->mask, __ATOMIC_ACQUIRE)
               ? POLL_READABLE : 0;
}

static int signalfd_release(struct file *f)
{
    kfree(f->private, sizeof(struct signalfd));
    return 0;
}

static const struct file_ops signalfd_ops = {
    .name = "signalfd",
    .read = signalfd_read_op,
    .poll = signalfd_poll_op,
    .release = signalfd_release,
};

static long mask_from_user(u64 umask, u64 sigsetsize, u64 *mask)
{
    if (sigsetsize != sizeof(*mask))
        return -EINVAL;
    if (copy_from_user(mask, umask, sizeof(*mask)) < 0)
        return -EFAULT;
    *mask &= ~SIG_UNBLOCKABLE;
    return 0;
}

/* signalfd4(fd, mask, sigsetsize, flags): a new descriptor if `fd` is -1, or a new mask
 * for that one. */
long sc_signalfd4(struct syscall_regs *r)
{
    int fd = (int)(s32)arg0(r);
    u32 flags = (u32)arg3(r);
    struct signalfd *sfd;
    struct file *f;
    u64 mask;
    long rc;

    if (flags & ~(SFD_CLOEXEC | SFD_NONBLOCK))
        return -EINVAL;
    rc = mask_from_user(arg1(r), arg2(r), &mask);
    if (rc < 0)
        return rc;

    if (fd == -1) {
        sfd = kmalloc_zeroed(sizeof(*sfd));
        if (!sfd)
            return -ENOMEM;
        sfd->mask = mask;
        return fd_create(&signalfd_ops, sfd, O_RDWR | flags);
    }

    f = fd_get(current_task(), fd);
    if (!f)
        return -EBADF;
    rc = -EINVAL;
    if (f->ops == &signalfd_ops) {
        sfd = f->private;
        __atomic_store_n(&sfd->mask, mask, __ATOMIC_RELEASE);
        /* Something that is pending already may be in the new mask. */
        wait_queue_wake(&signal_arrivals);
        rc = fd;
    }
    file_put(f);
    return rc;
}

/* rt_sigtimedwait(mask, info, timeout, sigsetsize): returns the signal, or -EAGAIN when
 * the time is up. */
long sc_rt_sigtimedwait(struct syscall_regs *r)
{
    struct waiter_entry entry;
    struct siginfo_t info;
    struct waiter waiter;
    u64 mask, deadline;
    long rc = mask_from_user(arg0(r), arg3(r), &mask);

    if (rc == 0)
        rc = poll_deadline_from_user(arg2(r), &deadline);
    if (rc < 0)
        return rc;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &signal_arrivals);
    for (;;) {
        waiter_reset(&waiter);
        rc = signal_take(mask, &info);
        if (rc)
            break;
        if (ktime_mono_ns() >= deadline)
            rc = -EAGAIN;
        else if (signal_interrupted())
            rc = -EINTR;
        if (rc)
            break;
        waiter_sleep(&waiter, deadline);
    }
    wait_queue_remove(&entry.entry);
    if (rc > 0 && arg1(r) && copy_to_user(arg1(r), &info, sizeof(info)) < 0)
        rc = -EFAULT;
    return rc;
}
