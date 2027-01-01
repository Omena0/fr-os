# Debug Filesystem

## Overview

The OS exposes kernel state to userspace through two pseudo-filesystems:
- `/proc`: process and system information, as on Linux.
- `/debug`: raw kernel debugging interfaces (not for general applications). Planned.

Neither filesystem stores data on disk. Their files are generated on-demand when read.

## `/proc`

See [procfs.md](../filesystem/procfs.md) for what there is. Planned: `interrupts`, `kallsyms` (the symbols of the kernel), `modules`, and `mem` for each process.

## `/debug` Layout

```
/debug/
  tracing/
    enable            — write 1/0 to enable/disable all tracepoints
    tracepoints/      — one directory per tracepoint
      sched_switch/
        enable        — enable this specific tracepoint
        format        — event format description
    trace_pipe        — blocking read to stream events from ring buffers
    trace             — snapshot of current ring buffer contents
    per_cpu/
      cpu0/           — ring buffer for CPU 0
      cpu1/
  pmu/
    cpu0/
      fixed0          — fixed counter 0 (instructions retired)
      fixed1          — fixed counter 1 (core cycles)
      prog0           — programmable counter 0
  klog              — kernel event log (structured messages)
  panic_log         — last panic backtrace (if any)
  slab_info         — SLAB allocator statistics per cache
  buddy_info        — buddy allocator free list sizes
```

## Mounting

The kernel mounts `/proc` at boot. `/debug` will be mounted by hand:

```sh
mount -t debug debug /debug
```

## Related Documents

- [overview.md](overview.md)
- [kernel-tracing.md](kernel-tracing.md)
- [observability-api.md](observability-api.md)
- [security/capabilities.md](../security/capabilities.md)
