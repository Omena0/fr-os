# Time

## Clocks

| Clock | What it is |
|---|---|
| `CLOCK_MONOTONIC` | The time since the start, from the TSC. Nothing changes it. `ktime_mono_ns()` in the kernel |
| `CLOCK_MONOTONIC_RAW`, `CLOCK_BOOTTIME` | The same |
| `CLOCK_REALTIME` | The time of day, in UTC. `ktime_realtime_ns()` |
| `CLOCK_PROCESS_CPUTIME_ID`, `CLOCK_THREAD_CPUTIME_ID` | CPU time. Can be read, and not waited for |

`time/clock.c` measures the TSC against the 8254 at the start, and reads the time of day from the clock of the PC (the RTC) once. Everything in the kernel that waits does so by the monotonic clock: see `timer.h` for timers and [Waiting](../ipc/waiting.md).

## The Time of Day

`time/wall_clock.c` makes it from the monotonic clock: a point in time, and a speed from there. Root can change both.

- `clock_settime` sets the time (`date -s`). The clock of the PC keeps its own, so the next start has the old time again. A time at which the system would have started before 1970 is refused.
- `adjtimex`, or `clock_adjtime`, makes the clock faster or slower, by up to 10% with `ADJ_TICK` and up to 0.05% more with `ADJ_FREQUENCY`. This is for programs that compare it with a better one.
- `adjtime`, which is `ADJ_OFFSET_SINGLESHOT`, makes up for a difference bit by bit, 500 µs each second. The clock never goes back for that.

`ADJ_OFFSET`, where the kernel finds the right speed itself, is not supported and fails with `EINVAL`.

## Waiting for a Time of Day

A wait until 15:00 has to end when somebody sets the clock to 16:00, and to go on when it is set to 14:00. A wait for an hour does not care. Everything that takes an absolute time of `CLOCK_REALTIME` therefore keeps that, and converts it again after each change:

- Timers started with `timer_start_wall()`, which are those of `timer_settime` and `timerfd_settime`. The change puts them in order again.
- `clock_nanosleep` and futexes are also on the queue `wall_clock_changes`, and look at the clock again when that is woken.

A `timerfd` with `TFD_TIMER_CANCEL_ON_SET` tells its program that the clock was set: a read fails with `ECANCELED`, once for each time that it finds out. A change of speed does not count.
