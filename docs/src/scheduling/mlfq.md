# MLFQ: Normal Tasks

Every task that is neither real-time nor idle is on one of 8 levels. Level 0 runs first. A task moves down when it uses the processor a lot, and up when it waits, so programs that somebody types at stay in front without being told to.

| Level | Time on it, in ticks | |
|---|---|---|
| 0 | 5 | 50 ms |
| 1 | 10 | 100 ms |
| 2 | 20 | 200 ms |
| 3 | 40 | 400 ms |
| 4 | 80 | 800 ms |
| 5 | 120 | 1.2 s |
| 6 | 160 | 1.6 s |
| 7 | 200 | 2 s |

The constants are `MLFQ_*` in `src/kernel/include/sched.h`. A tick is 10 ms.

## Rules

1. A new task starts on level 0, and a child on the level of its parent.
2. A task that has used up its time goes down one level, and gets the whole time of that one. On level 7 it stays.
3. A task that wakes goes up one level: see [CPU accounting](mlfq-cpu-accounting.md#waking).
4. A task that has waited too long for the processor goes up one level: see [aging](mlfq-aging.md).
5. On one level the tasks take turns. One that had to let others run goes to the end of the queue, and one that wakes to the front.
6. A task runs until its time is up, until it waits, or until one on a higher level is ready.

## nice

`struct task` has a nice value, and `sched_set_policy()` would start a task with a positive one on a level up to 3. No system call sets either of them yet.

## Related Documents

- [mlfq-priority-queues.md](mlfq-priority-queues.md)
- [mlfq-aging.md](mlfq-aging.md)
- [mlfq-cpu-accounting.md](mlfq-cpu-accounting.md)
- [overview.md](overview.md)
