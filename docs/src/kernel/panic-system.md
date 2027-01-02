# Kernel Panics

When the kernel finds that it cannot go on, it says everything that helps to find out why, on the serial port and on the screen, and stops. `src/kernel/core/panic.c` does that.

```c
panic("no memory for the table of inodes");
BUG_ON(order > MAX_ORDER);                      /* panics if it is true */
ASSERT_MSG(free < total, "%u of %u", free, total);   /* panics if it is not */
```

An exception in the kernel, such as an access to an address that is not mapped, is one too. An exception in a program only ends that program, and gives one line that starts with `#EXC`.

## The Report

```
 KERNEL PANIC  page fault: read of 0x0000000000000018, which is not mapped

In:      crash_read+0x7/0xd (module test_crash)
Process: insmod, pid 5
Kernel:  Fr Core 0E (3f832d0), cpu 0, up 0.110 s

Registers:
  rip   ffffffffc0000007  rsp   ffffc0000014bd98  rbp   ffffc0000014bda0
  ...
Code: 48 8b 05 f9 1f 00 00 [8b] 00 83 c0 01 c3 0f 1f 00 ff 25 fa 1f 00 00 66

Called from:
? ffffffffc0000095  crash_init+0x75/0xad (module test_crash)
  ffffffff80031f8e  module_load+0x48e/0x620 (module/module.c)
  ffffffff80043db9  load+0x59/0x90 (syscalls/modules.c)
  ...

Tasks:
      1 init            sleeps   wait_for_event+0x520/0x5b0 (proc/wait.c)
      5 insmod          running
Memory: 4153120 of 4156408 KiB are free

Last messages:
  ...
  [    0.108112] module: test_crash: 12 KiB at 0xffffffffc0000000
```

| Part | |
|---|---|
| `In` | The function, how far into it and how long it is, and its source file below `src/kernel/`. The directory is the subsystem |
| `Process` | Who was running. It did not have to do with it if the calls show an interrupt |
| `Registers`, `Code` | Only for an exception. The instruction that failed starts at the brackets |
| `Called from` | The innermost call first. A line with `?` is what was on top of the stack: the caller if the function has no frame, and otherwise it may be an old address |
| `Tasks` | What the others do, and in which function they wait |
| `Last messages` | The last ten [messages](logging.md), also those that were not shown |

`addr2line -e build/kernel.elf ADDRESS` gives the line for an address.

The report takes no locks and allocates no memory. If it fails itself, that is reported on the serial port only.

## Names and Calls

`symbols.h` has both parts for everybody: `symbol_find()` says what is at an address, and `stack_walk()` who called.

- The kernel is linked twice. `tools/symbols.py` makes a table of the functions from the first image, which the second one has in it. The code comes first in the image, so the table moves none of it, and the build checks that.
- The loader keeps the functions of each [module](module-system.md).
- The kernel and its modules are built with frame pointers, so that each call leaves a link to the one before, and without turning a call at the end of a function into a jump, which would hide the function.

`/proc/kallsyms` lists all functions, and `/proc/PID/stack` says where in the kernel a process waits. That also helps with a process that hangs.

## Testing

`make panic-smoke` stops the kernel in several ways with the module `test_crash`, and checks the report.

## Related Documents

- [logging.md](logging.md)
- [interrupt-handling.md](interrupt-handling.md)
- [filesystem/procfs.md](../filesystem/procfs.md)
