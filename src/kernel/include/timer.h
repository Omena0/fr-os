/*
 * timer.h - doing something at a later time.
 *
 * A timer expires once, or again and again with an interval. It is never early, and a few
 * microseconds late, or up to a tick of 10 ms if the kernel cannot be interrupted or if the
 * processor has no timer. An interval that is too short for that is not lost: the timer counts
 * how often it should have expired.
 */
#ifndef TIMER_H
#define TIMER_H

#include <types.h>
#include <list.h>

struct timer;

/* Called from an interrupt with interrupts off and the timer lock held, after
 * timer->expirations went up. It may wake tasks and send signals, and must not call
 * anything in this file. */
typedef void (*timer_fn)(struct timer *timer);

struct timer {
    struct list_head node;      /* on the list of running timers, by time */
    timer_fn expired;
    bool running;
    u64 next;                   /* ktime_mono_ns() of the next expiry */
    u64 wall;                   /* `next` as a time of the wall clock, or 0 if it is not one */
    u64 interval;               /* ns, or 0 to expire once */
    u64 expirations;            /* that nobody has taken yet */
};

/* The time to the next expiry and the interval, in ns. `left` is 0 for a timer that is
 * not running. */
struct timer_setting {
    u64 left;
    u64 interval;
};

void timer_init(struct timer *timer, timer_fn expired);

/* Run until `next`, replacing what the timer did before and forgetting expirations
 * that were not taken. `old` may be NULL. */
void timer_start(struct timer *timer, u64 next, u64 interval,
                 struct timer_setting *old);

/* The same until a time of the wall clock, also if that is set or changes its speed. */
void timer_start_wall(struct timer *timer, u64 wall, u64 interval,
                      struct timer_setting *old);
void timers_wall_clock_changed(void);

/* When this returns, timer->expired is not running and will not run again. Not to be
 * called with a lock held that the function takes. */
void timer_stop(struct timer *timer, struct timer_setting *old);

struct timer_setting timer_get(struct timer *timer);

/* How often the timer has expired since the last call. */
u64 timer_take(struct timer *timer);

/* The timer calls with a struct itimerspec. A `value` of 0 stops the timer. With
 * `absolute` it is a time of `clock`, and otherwise a time from now. */
long itimerspec_from_user(u64 from, u64 *value, u64 *interval);
long itimerspec_to_user(u64 to, struct timer_setting s);
void timer_set_from_user(struct timer *timer, int clock, bool absolute,
                         u64 value, u64 interval, struct timer_setting *old);

/* After an interrupt of the clock: do what is due. This can switch to another task. */
void timer_run(void);

#endif /* TIMER_H */
