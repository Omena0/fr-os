# Kernel Messages

What happens in the kernel is written with `klog`. It goes to the screen, to the serial port and to memory, where `dmesg` finds it.

```c
#include <klog.h>

KLOG_SUBSYSTEM("nvme");                 /* once in each file */

klog(KLOG_INFO, "%s: %llu MiB", disk->name, size);
klog(KLOG_ERROR, "the controller does not answer");
```

A message is one line of at most 511 bytes, and needs no newline. The format is that of `printf`, without floating-point numbers. `klog` allocates nothing and never sleeps.

| Level | Number | For |
|---|---|---|
| `KLOG_DEBUG` | 0 | Details that only help with a bug in that part |
| `KLOG_INFO` | 1 | What was found and what is ready |
| `KLOG_WARN` | 2 | Something is wrong, and it goes on |
| `KLOG_ERROR` | 3 | Something did not work |
| `KLOG_FATAL` | 4 | It cannot go on |

Do not write a message for something that programs do all the time, such as starting a process: those push out the others.

## On the Screen

```
[    0.078606 cpu0  nvme       /I] nvme0n1: 64 MiB
```

That is the time since the boot in seconds, the processor, the subsystem and the level. The time comes from the TSC of the processor. KVM tells a guest how fast it is, and so do many processors of Intel (CPUID leaf 0x15). Otherwise the kernel measures it at boot, against the PIT. Until then the time is 0.

Two words on the command line of the kernel say from which level on messages are shown: `loglevel=N` during the boot (0 if it is not there), and `postloglevel=N` when init runs (2). With `run.sh` they are arguments, as in `./run.sh loglevel=0 postloglevel=0`; see [run-script.md](../build/run-script.md). `klog_set_subsystem_level()` sets it for one subsystem.

## In Memory

The last messages are in a ring of 128 KiB (`klog_buffer.h`), about a thousand of them. A new one replaces the oldest. Those from `KLOG_INFO` on are kept even if they are not shown, and `KLOG_DEBUG` only if it is shown at that time.

The report of a [panic](panic-system.md) ends with the last ten.

## For Programs

`/dev/kmsg` has the format of Linux. Only root can open it, as there are addresses of the kernel in it.

```
6,41,78606,-;nvme0n1: 64 MiB
 SUBSYSTEM=nvme
 CPU=0
```

The first line has the level as in `syslog`, the number of the message, the time in microseconds, and the text. In the text, a byte that is no printable ASCII character, and a backslash, is `\xNN`.

| Call | |
|---|---|
| `read` | The next message. `EINVAL` if it does not fit. It waits for one, or is `EAGAIN` with `O_NONBLOCK`. `EPIPE`, once, if messages were replaced before they were read |
| `write` | Adds a message from the subsystem `user`. It can start with a level, as in `<3>text` |
| `lseek` | To the oldest message with `SEEK_SET`, or behind the newest with `SEEK_END`. The offset is 0 |
| `poll` | Readable if there is a message that was not read |

Who waits is woken by the next tick of the clock, up to 10 ms later. A message can come from code that holds the locks of the scheduler, where waking somebody is not possible.

`dmesg` prints them. `dmesg -l warn+` shows only what went wrong, `-T` has the date, and `-w` waits for more. `dmesg --help` lists the rest.

## Not There Yet

- A daemon that writes them to `/var/log`, and `syslog(3)` for programs.
- Values with a name in a message, to search for.
- A limit for messages that come too often.

## Related Documents

- [panic-system.md](panic-system.md)
- [early-boot.md](early-boot.md)
- [bootloader/serial-output.md](../bootloader/serial-output.md)
- [debugging/serial-diagnostics.md](../debugging/serial-diagnostics.md)
