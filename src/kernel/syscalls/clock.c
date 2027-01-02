/*
 * clock.c - reading the clocks and sleeping by them.
 */
#include <types.h>
#include <ktime.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <waitqueue.h>
#include <wall_clock.h>
#include <cred.h>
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

long sc_clock_settime(struct syscall_regs *r)
{
    struct timespec ts;
    u64 ns;

    if (copy_from_user(&ts, arg1(r), sizeof(ts)) < 0)
        return -EFAULT;
    if ((int)(s32)arg0(r) != CLOCK_REALTIME || !timespec_to_ns(&ts, &ns))
        return -EINVAL;
    return capable(CAP_SYS_TIME) ? wall_clock_set(ns) : -EPERM;
}

/* Everybody may look. */
long sc_clock_adjtime(struct syscall_regs *r)
{
    struct timex tx;
    long rc;

    if ((int)(s32)arg0(r) != CLOCK_REALTIME)
        return -EINVAL;
    if (copy_from_user(&tx, arg1(r), sizeof(tx)) < 0)
        return -EFAULT;
    if (tx.modes && tx.modes != ADJ_OFFSET_SS_READ && !capable(CAP_SYS_TIME))
        return -EPERM;
    rc = wall_clock_adjust(&tx);
    if (rc >= 0 && copy_to_user(arg1(r), &tx, sizeof(tx)) < 0)
        rc = -EFAULT;
    return rc;
}

/* Returns 0 at the time `ns` of the clock, or -EINTR. */
static long sleep_until(int clock, u64 ns)
{
    struct waiter_entry changes = { 0 };
    struct waiter waiter;
    long rc = 0;

    waiter_init(&waiter);
    if (clock == CLOCK_REALTIME)
        waiter_add(&waiter, &changes, &wall_clock_changes);
    for (;;) {
        waiter_reset(&waiter);
        if (clock_now(clock) >= ns)
            break;
        if (signal_interrupted()) {
            rc = -EINTR;
            break;
        }
        waiter_sleep(&waiter, clock_to_mono(clock, ns));
    }
    wait_queue_remove(&changes.entry);
    return rc;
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
    rc = sleep_until(CLOCK_MONOTONIC, deadline);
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
    return sleep_until(clock, ns);
}
