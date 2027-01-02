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

These were the results on 2 January 2027, on an AMD processor (Zen 4):

| | Fr OS | Linux 7.4 | without mitigations |
|---|---|---|---|
| `getppid` | 75 ns | 267 ns | 39 ns |
| `clock_gettime` | 109 ns | 21 ns | 20 ns |
| `fork-exit` | 37 µs | 52 µs | 21 µs |
| `fork-exec` | 83 µs | 200 µs | 112 µs |
| `pipe-round-trip` | 1.7 µs | 4.6 µs | 1.7 µs |
| `pipe` | 5.8 GB/s | 6.4 GB/s | 11.6 GB/s |
| `page-fault` | 0.52 µs | 1.13 µs | 0.46 µs |
| `malloc-free` | 22 ns | 3 ns | 3 ns |
| `stat` | 0.42 µs | 0.74 µs | 0.21 µs |
| `file-read` | 18 GB/s | 20 GB/s | 31 GB/s |

Linux reads the clock without a system call (vDSO), and its `malloc` is that of glibc, which keeps a list of free blocks for each thread.

In Fr OS, `bench` can also be started by hand: `bench --only pipe`, or `bench --disk /root`.

## Related Documents

- [Performance mandate](../architecture/performance-mandate.md)
- [Testing](testing.md)
