/*
 * itimerspec.c - timers as programs set and read them, with struct itimerspec.
 */
#include <ktime.h>
#include <process.h>
#include <timer.h>
#include <uapi/errno.h>

long itimerspec_from_user(u64 from, u64 *value, u64 *interval)
{
    struct itimerspec its;

    if (copy_from_user(&its, from, sizeof(its)) < 0)
        return -EFAULT;
    if (!timespec_to_ns(&its.it_value, value) ||
        !timespec_to_ns(&its.it_interval, interval))
        return -EINVAL;
    return 0;
}

long itimerspec_to_user(u64 to, struct timer_setting s)
{
    struct itimerspec its = { ns_to_timespec(s.interval),
                              ns_to_timespec(s.left) };

    return copy_to_user(to, &its, sizeof(its)) < 0 ? -EFAULT : 0;
}

void timer_set_from_user(struct timer *timer, int clock, bool absolute,
                         u64 value, u64 interval, struct timer_setting *old)
{
    if (!value)
        timer_stop(timer, old);
    else
        timer_start(timer, absolute ? clock_to_mono(clock, value)
                                    : ktime_deadline(value), interval, old);
}
