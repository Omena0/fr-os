/*
 * wall_clock.h - CLOCK_REALTIME: what the time of day is, and changing it.
 *
 * It is the monotonic clock, which nothing changes, with an offset and a speed. To wait until
 * a time of it, convert that with clock_to_mono(), and do it again after a wakeup from
 * `wall_clock_changes`. A timer does that itself, see timer_start_wall().
 */
#ifndef WALL_CLOCK_H
#define WALL_CLOCK_H

#include <stdbool.h>
#include <types.h>
#include <uapi/timex.h>

struct wait_queue;

/* Woken after each change of the time or of the speed. */
extern struct wait_queue wall_clock_changes;

/* How often the time has jumped since the start. */
u32 wall_clock_jumps(void);

/* The start: it is `ns` after 1970 when ktime_mono_ns() is 0. */
void wall_clock_init(u64 ns);

/* When ktime_realtime_ns() will be at least `ns`, as ktime_mono_ns(). */
u64 wall_clock_to_mono(u64 ns);

/* Set the time. -EINVAL if the system would have started before 1970. */
long wall_clock_set(u64 ns);

/* Change what tx->modes says, and then fill in the rest. Returns TIME_*, or -EINVAL. */
long wall_clock_adjust(struct timex *tx);

#endif /* WALL_CLOCK_H */
