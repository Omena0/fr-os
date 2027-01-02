/*
 * clock.c - reading the clocks and sleeping by them.
 */
#include <types.h>
#include <ktime.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

long sc_clock_gettime(struct syscall_regs *r)
{
    struct timespec ts;
    int clock = (int)(s32)arg0(r);
    struct usage used;

    /* These two can be read, but nothing can wait for them. */
    if (clock == CLOCK_PROCESS_CPUTIME_ID || clock == CLOCK_THREAD_CPUTIME_ID) {
        used = clock == CLOCK_THREAD_CPUTIME_ID ? usage_of_thread(current_task())
                                                : usage_of_process(current_task()->process);
        ts = ns_to_timespec(ktime_cycles_to_ns(used.user + used.system));
    } else if (clock_is_valid(clock)) {
        ts = ns_to_timespec(clock_now(clock));
    } else {
        return -EINVAL;
    }
    return copy_to_user(arg1(r), &ts, sizeof(ts)) < 0 ? -EFAULT : 0;
}

/* Returns 0 at the deadline, or -EINTR. */
static long sleep_until(u64 deadline)
{
    struct waiter waiter;

    waiter_init(&waiter);
    while (ktime_mono_ns() < deadline) {
        if (signal_interrupted())
            return -EINTR;
        waiter_sleep(&waiter, deadline);
    }
    return 0;
}

/* Sleep for the time at `ureq`, and store what is left of it at `urem`, if that is
 * not 0. */
static long sleep_for(u64 ureq, u64 urem)
{
    struct timespec ts;
    u64 ns, deadline, now;
    long rc;

    if (copy_from_user(&ts, ureq, sizeof(ts)) < 0)
        return -EFAULT;
    if (!timespec_to_ns(&ts, &ns))
        return -EINVAL;
    deadline = ktime_deadline(ns);
    rc = sleep_until(deadline);
    if (!urem)
        return rc;
    now = ktime_mono_ns();
    ts = ns_to_timespec(deadline > now ? deadline - now : 0);
    return copy_to_user(urem, &ts, sizeof(ts)) < 0 ? -EFAULT : rc;
}

long sc_nanosleep(struct syscall_regs *r)
{
    return sleep_for(arg0(r), arg1(r));
}

long sc_clock_nanosleep(struct syscall_regs *r)
{
    int clock = (int)(s32)arg0(r);
    struct timespec ts;
    u64 ns;

    if (!clock_is_valid(clock) || (arg1(r) & ~(u64)TIMER_ABSTIME))
        return -EINVAL;
    if (!(arg1(r) & TIMER_ABSTIME))
        return sleep_for(arg2(r), arg3(r));
    if (copy_from_user(&ts, arg2(r), sizeof(ts)) < 0)
        return -EFAULT;
    if (!timespec_to_ns(&ts, &ns))
        return -EINVAL;
    return sleep_until(clock_to_mono(clock, ns));
}
