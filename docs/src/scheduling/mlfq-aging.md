# MLFQ Aging

Without aging, tasks on the upper levels could keep one on level 7 from ever running.

`sched_aging_pass()` runs in every 10th tick, so every 100 ms (`SCHED_AGING_INTERVAL`). It looks at the ready tasks on the levels 1 to 7. One that has not had the processor for more than `level * MLFQ_AGE_TICKS` ticks, which is one second for each level, goes up by one level. There it has the whole time of that level, and the wait starts anew.

From level 7 to level 0 that is at most 7 + 6 + ... + 1 = 28 seconds, and a little for the intervals. Usually a task runs long before that.

The pass goes from the lowest level up, so a task moves by one level at most each time. It holds the lock of the run queue, and there is no thread for it.

## Related Documents

- [mlfq.md](mlfq.md)
- [mlfq-cpu-accounting.md](mlfq-cpu-accounting.md)
