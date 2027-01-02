/*
 * timerfd.c - timerfd_create(2): a timer behind a descriptor.
 *
 * A read returns how often the timer has expired since the last one, and waits until
 * that is at least once. It can also tell that somebody has set the clock.
 */
#include <types.h>
#include <kstring.h>
#include <ktime.h>
#include <poll.h>
#include <process.h>
#include <syscall.h>
#include <task.h>
#include <timer.h>
#include <waitqueue.h>
#include <wall_clock.h>
#include <uapi/errno.h>
#include "syscalls.h"

struct timerfd {
    struct timer timer;
    int clock;
    struct wait_queue expired;
    /* With TFD_TIMER_CANCEL_ON_SET: */
    bool tell_jumps;
    u32 jumps;                  /* that the program knows of */
    struct wait_entry clock_changes;
};

static void timerfd_expired(struct timer *timer)
{
    wait_queue_wake(&list_entry(timer, struct timerfd, timer)->expired);
}

static void clock_changed(struct wait_entry *entry)
{
    wait_queue_wake(&list_entry(entry, struct timerfd, clock_changes)->expired);
}

static bool has_jumped(const struct timerfd *tfd)
{
    return __atomic_load_n(&tfd->tell_jumps, __ATOMIC_ACQUIRE) &&
           tfd->jumps != wall_clock_jumps();
}

static ssize_t timerfd_try_read(struct file *f, void *buf, size_t count)
{
    struct timerfd *tfd = f->private;
    u64 times;

    (void)count;
    if (has_jumped(tfd)) {
        tfd->jumps = wall_clock_jumps();
        timer_take(&tfd->timer);
        return -ECANCELED;
    }
    times = timer_take(&tfd->timer);
    if (!times)
        return -EAGAIN;
    memcpy(buf, &times, sizeof(times));
    return sizeof(times);
}

static ssize_t timerfd_read_op(struct file *f, void *buf, size_t count)
{
    struct timerfd *tfd = f->private;

    if (count < sizeof(u64))
        return -EINVAL;
    return file_wait_io(f, &tfd->expired, timerfd_try_read, buf, count);
}

static u32 timerfd_poll_op(struct file *f, struct poll_table *table)
{
    struct timerfd *tfd = f->private;

    poll_wait(table, &tfd->expired);
    return __atomic_load_n(&tfd->timer.expirations, __ATOMIC_ACQUIRE) || has_jumped(tfd)
               ? POLL_READABLE : 0;
}

static int timerfd_release(struct file *f)
{
    struct timerfd *tfd = f->private;

    timer_stop(&tfd->timer, NULL);
    wait_queue_remove(&tfd->clock_changes);
    kfree(tfd, sizeof(*tfd));
    return 0;
}

static const struct file_ops timerfd_ops = {
    .name = "timerfd",
    .read = timerfd_read_op,
    .poll = timerfd_poll_op,
    .release = timerfd_release,
};

long sc_timerfd_create(struct syscall_regs *r)
{
    int clock = (int)(s32)arg0(r);
    u32 flags = (u32)arg1(r);
    struct timerfd *tfd;

    if (!clock_is_valid(clock) || (flags & ~(TFD_CLOEXEC | TFD_NONBLOCK)))
        return -EINVAL;
    tfd = kmalloc_zeroed(sizeof(*tfd));
    if (!tfd)
        return -ENOMEM;
    timer_init(&tfd->timer, timerfd_expired);
    wait_queue_init(&tfd->expired);
    tfd->clock = clock;
    if (clock == CLOCK_REALTIME)
        wait_queue_add(&wall_clock_changes, &tfd->clock_changes, clock_changed);
    return fd_create(&timerfd_ops, tfd, O_RDWR | flags);
}

/* The file of a timerfd, with a reference, or NULL and an error. */
static struct file *timerfd_get(int fd, long *error)
{
    struct file *f = fd_get(current_task(), fd);

    if (f && f->ops == &timerfd_ops)
        return f;
    *error = f ? -EINVAL : -EBADF;
    if (f)
        file_put(f);
    return NULL;
}

long sc_timerfd_settime(struct syscall_regs *r)
{
    struct timer_setting old;
    struct timerfd *tfd;
    struct file *f;
    u64 value, interval, flags = arg1(r);
    long rc;

    if (flags & ~(u64)(TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET))
        return -EINVAL;
    rc = itimerspec_from_user(arg2(r), &value, &interval);
    if (rc < 0 || !(f = timerfd_get((s32)arg0(r), &rc)))
        return rc;
    tfd = f->private;
    tfd->jumps = wall_clock_jumps();
    __atomic_store_n(&tfd->tell_jumps, tfd->clock == CLOCK_REALTIME &&
                     flags == (TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET), __ATOMIC_RELEASE);
    timer_set_from_user(&tfd->timer, tfd->clock, (flags & TFD_TIMER_ABSTIME) != 0, value,
                        interval, &old);
    file_put(f);
    return arg3(r) ? itimerspec_to_user(arg3(r), old) : 0;
}

long sc_timerfd_gettime(struct syscall_regs *r)
{
    struct timer_setting s;
    long rc = 0;
    struct file *f = timerfd_get((s32)arg0(r), &rc);

    if (!f)
        return rc;
    s = timer_get(&((struct timerfd *)f->private)->timer);
    file_put(f);
    return itimerspec_to_user(arg1(r), s);
}
