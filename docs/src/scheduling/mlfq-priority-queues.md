# MLFQ Priority Queues

Each processor has a `struct runqueue` (`src/kernel/include/sched.h`), with a list for each of the 8 levels, and `mlfq_bitmap`, with a bit for each list that is not empty. So finding the first task takes the same time however many there are.

The same structure has the queues of the [real-time](realtime-scheduler.md) and [deadline](deadline-scheduling.md) tasks, which come first.

- `rq_enqueue_locked()` puts a task at the end of the list of its level, or at the front if it has just woken.
- `rq_pick_locked()` takes the first task of the highest class and level that has one. If there is none, the idle task runs.
- `rq_has_higher_locked()` says if somebody should run instead of a given task.

The task that runs is in no list. All of this happens under the lock of the run queue, with interrupts off.

## Related Documents

- [mlfq.md](mlfq.md)
- [per-core-runqueues.md](per-core-runqueues.md)
