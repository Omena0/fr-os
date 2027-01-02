# MLFQ CPU Accounting

Two things are counted, for different purposes.

## Time on a Level

`exec_budget` in `struct task` is the number of ticks that the task has left on its level. Each tick takes one from the task that runs. At 0 the task goes down a level, and `task_reset_budget()` gives it the time of that one.

Waiting does not fill it up. Otherwise a program could wait for a moment shortly before its time is up, and stay on level 0 for ever. A task that gives up the processor between two ticks each time is still not charged, as only ticks count.

### Waking

A task that wakes goes up one level and gets the whole time of it, as it probably waited for a key or a disk. That happens once: `io_boost` is set then, and cleared when the task has gone down a level, or up by [aging](mlfq-aging.md). Real-time tasks have no levels.

## Time That Is Reported

What `getrusage`, `times`, `/proc/PID/stat` and the CPU clocks tell is exact, and has nothing to do with ticks: the time is taken on each way into the kernel and out of it. See `src/kernel/include/usage.h`.

## The Tick

`sched_tick()` runs 100 times a second:

1. Hand the time that was used to the process.
2. Charge the task, and move it down if its time is up.
3. Check the limit for CPU time.
4. Every 10th time, look for tasks that have waited too long.
5. Switch, if the time is up or a task on a higher level is ready.

Timers and sleeping tasks do not depend on it: see [the tick](../kernel/interrupt-handling.md#the-tick).

## Related Documents

- [mlfq.md](mlfq.md)
- [mlfq-aging.md](mlfq-aging.md)
- [mlfq-priority-queues.md](mlfq-priority-queues.md)
