/*
 * ktime.h — kernel timekeeping.
 *
 * Two clocks:
 *   ktime_mono_ns()      monotonic since ktime_init(), TSC-backed when the
 *                        CPU frequency was measured, ticks otherwise.
 *   ktime_realtime_ns()  Unix time: the CMOS RTC read once at init, and from
 *                        then on the monotonic clock. Programs can set it and
 *                        change its speed (wall_clock.h).
 *
 * The RTC is the only wall-clock source a PC guest has; QEMU sets it from the
 * host at start-up (UTC by default). The TSC gives the resolution the 100 Hz
 * PIT cannot, and it is calibrated against the PIT, so the oscillator in the
 * chain is the PIT's 1.193182 MHz crystal.
 */
#ifndef KTIME_H
#define KTIME_H

#include <stdbool.h>
#include <types.h>
#include <uapi/syscall.h>

#define NSEC_PER_SEC 1000000000ull

/* Capture the RTC and the clocksource origin. Call once, after the timer is
 * running and before user space needs the time. */
void ktime_init(void);

/* Nanoseconds since ktime_init(). */
u64 ktime_mono_ns(void);

/* The value that the TSC has at that time. */
u64 ktime_mono_to_tsc(u64 ns);

/* A faster clock for measuring. Only the differences mean something. */
u64 ktime_cycles(void);
u64 ktime_cycles_to_ns(u64 cycles);

/* Seconds since the Unix epoch, with nanosecond resolution. Falls back to
 * uptime if the RTC could not be read. */
u64 ktime_realtime_ns(void);

/* The clocks of clock_gettime(2), by their CLOCK_* number. clock_to_mono() converts a
 * time of one to ktime_mono_ns(). For CLOCK_REALTIME that is right until somebody changes the
 * clock, and a time that has passed becomes some time that has passed. */
bool clock_is_valid(int clock);
u64 clock_now(int clock);
u64 clock_to_mono(int clock, u64 ns);

/* ktime_mono_ns() plus `ns`, or the highest value if that is too far off. */
u64 ktime_deadline(u64 ns);

/* Convert a time from a program. False if a field is out of range. A time too long
 * for the result becomes the highest value. */
bool timespec_to_ns(const struct timespec *ts, u64 *ns);
bool timeval_to_ns(const struct timeval *tv, u64 *ns);
struct timespec ns_to_timespec(u64 ns);
struct timeval ns_to_timeval(u64 ns);

#endif
