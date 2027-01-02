# Benchmarks

`make bench` measures how fast Fr OS is, and compares it with Linux. It takes about a minute, and needs KVM and a kernel in `/boot` that can be read, with `virtio_blk` and `ext4` built in. `tools/bench.py --kernel FILE` uses another one.

## What Is Compared

The program is `bench` (`src/userspace/bench/bench.c`), which uses only what POSIX has. It is compiled twice: with Fr Libc, and with the C library of the build machine. So differences in the libraries count too, as they do for other programs.

Both systems run in the same kind of virtual machine, one after the other, with one processor and the same disk. Linux has nothing but the kernel and this program. It runs twice:

- as it is, with what it does against the faults of processors (Spectre and others),
- with `mitigations=off`. Fr OS does nothing of that kind, so this is the fair comparison for everything that enters the kernel.

`compute` uses no part of the system. If it differs, something else kept the machine busy, and the other numbers are worth nothing.

## Reading the Numbers

Each measurement repeats an operation for at least 40 ms, does that five times, and shows the fastest. The last column compares Fr OS with the faster Linux.

| Name | One operation |
|---|---|
| `getppid`, `clock_gettime`, `read-1-byte` | One call |
| `signal` | `raise()`, with a handler |
| `fork-exit`, `fork-exec`, `thread` | Until the parent has waited for it |
| `pipe-round-trip` | A byte to another process and back: two switches |
| `pipe`, `memcpy`, `file-read`, `file-write` | 64 KiB, shown as speed |
| `page-fault` | The first write to a page of new memory |
| `open-close`, `stat`, `create-unlink` | One file in `/tmp`, which is in memory |
| `disk-*` | The same on the disk. Only `disk-write-fsync` waits for it, and depends on what the host does |

In Fr OS, `bench` can also be started by hand: `bench --only pipe`, or `bench --disk /root`.

## Related Documents

- [Performance mandate](../architecture/performance-mandate.md)
- [Testing](testing.md)
