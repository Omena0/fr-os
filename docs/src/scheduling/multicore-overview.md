# Multicore Overview

**Only one processor runs.** Nothing starts the others yet, and QEMU is started with one. The data structures are ready for more:

- `percpu_data[MAX_CPUS]`, which the base of GS points to, has the current task, the kernel stack and the preemption depth.
- `sched_runqueues[MAX_CPUS]` has a [run queue](per-core-runqueues.md) for each.
- A task has a mask of the processors it may run on ([affinity](cpu-affinity.md)).
- A task for another processor goes to one list, `global_queue`. That processor takes it from there in `schedule()`, with `sched_drain_global()`.
- Vectors for interrupts between processors are reserved in `interrupt.h`, and not used.

## What Is Missing

1. Finding the processors, in the MADT table of ACPI.
2. Starting them, with INIT and SIPI, and a page of code in the first MiB.
3. A timer, GDT, TSS and idle task for each.
4. Interrupts between them, to make another one switch tasks or flush its TLB.
5. [Load balancing](load-balancing.md), or [work stealing](work-stealing.md).
6. A test of every lock: much code is only known to work with one processor.

`TODO.md` has these as boxes.

## Related Documents

- [per-core-runqueues.md](per-core-runqueues.md)
- [cpu-affinity.md](cpu-affinity.md)
- [interrupt-handling.md](../kernel/interrupt-handling.md)
