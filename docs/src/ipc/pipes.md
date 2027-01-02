# Pipes

## Overview

Pipes provide a unidirectional byte stream between two processes. They are the simplest and most commonly used IPC mechanism in Unix systems.

## Two Types

| Type | Creation | Filesystem presence |
|---|---|---|
| Anonymous pipe | `pipe(fds)` syscall | None — between related processes, or through `/proc/<pid>/fd` |
| Named pipe (FIFO) | `mkfifo(path, mode)` + `open()` | Entry in filesystem; any process can open by path |

Inside the kernel there is one type. Every pipe belongs to an inode of type `S_IFIFO`, and `pipe()` makes one without a name in a filesystem in memory that is not mounted. The code is in `src/kernel/fs/pipe.c`.

## Ring Buffer Implementation

A pipe exists from the first `open` of its inode to the last `close`, and `i_pipe` of the inode points to it:

```c
struct pipe_side {
    u32 open;                   /* files that are open for it */
    u32 opened;                 /* how many there have been, which only grows */
    struct wait_queue changed;  /* there may be something to do for this side */
};

struct pipe {
    spinlock_t lock;
    u8 *buf;                    /* a ring of PIPE_CAPACITY (64 KiB) bytes */
    u32 head;                   /* the next byte to read */
    u32 count;
    struct pipe_side readers, writers;
};
```

## Write Path

`write(write_fd, buf, len)`:

1. Acquire pipe lock.
2. If there is no reader: fail with `EPIPE` and raise `SIGPIPE`, even when there is space.
3. Take the data in pieces of at most `PIPE_BUF` bytes. If the next piece fits: copy it whole into the ring buffer after the last byte. Increment `count`. Release lock.
4. If it does not fit: release lock. Block on `writers.changed` until there is space for all of it. With `O_NONBLOCK`, return `EAGAIN`, or the bytes written so far.
5. Wake any sleeping readers (`readers.changed`).
6. Return bytes written.

`poll` reports `POLLOUT` when `PIPE_BUF` bytes fit.

**Atomicity guarantee**: A write of ≤ `PIPE_BUF` (4096 bytes, POSIX minimum) is atomic — it either fully succeeds or blocks until it can complete without interleaving with other writers.

## Read Path

`read(read_fd, buf, len)`:

1. Acquire pipe lock.
2. If `count > 0`: copy `min(len, count)` bytes from `head`. Advance `head`. Decrement `count`. Release lock.
3. If pipe is empty:
   - If no writers (write end closed): return 0 (EOF).
   - Else: release lock. Block on `readers.changed`.
4. Wake any sleeping writers (`writers.changed`).
5. Return bytes read.

## End-of-File and SIGPIPE

- **EOF on read**: When all write ends of a pipe are closed (`writers.open == 0`) and the buffer is empty: `read` returns 0.
- **SIGPIPE on write**: When all read ends are closed (`readers.open == 0`): `write` sends `SIGPIPE` to the writing process (default action: terminate) and returns `-EPIPE` if the signal is caught or ignored.

## Zero-Copy Optimization (Same-Process)

For pipes where both ends are in the same process (e.g., a thread writes while another reads), a zero-copy path using page remapping is possible:

- Instead of copying bytes into the ring buffer, remap the source page directly as the pipe buffer.
- Receiver reads from the remapped page.
- This is activated when the write is page-aligned and page-sized.

This optimization is activated when the writer calls `vmsplice(write_fd, iov, ...)` (a planned feature).

## Named Pipes (FIFOs)

`mkfifo(path, mode)` makes an inode of type `S_IFIFO`, on ext4, in memory or on a 9P share. Only the name is in the filesystem: the data is never written to the disk, and what nobody has read is gone when the last descriptor is closed.

| `open` with | Somebody at the other end | Nobody |
|---|---|---|
| `O_RDONLY` | returns | waits for a writer |
| `O_RDONLY \| O_NONBLOCK` | returns | returns. `read` gives 0, and `poll` reports `POLLHUP` only after a writer has come and gone |
| `O_WRONLY` | returns | waits for a reader |
| `O_WRONLY \| O_NONBLOCK` | returns | `ENXIO` |
| `O_RDWR` | returns | returns; it is both ends |

Who waits is counted as open already, so that two processes find each other whoever comes first. It is enough that the other one has come, also if it has left again. A signal ends the waiting with `EINTR`.

`/dev/fd/N`, which is `/proc/self/fd/N`, opens a pipe once more by descriptor, for a program that only takes the name of a file. That never waits for a pipe without a name, since nobody new can come.

A pipe on a 9P share can be seen by the host, but data does not go between the two systems.

## Related Documents

- [fd-abstraction.md](fd-abstraction.md)
- [unix-sockets.md](unix-sockets.md)
- [ipc/overview.md](overview.md)
- [filesystem/vfs-api.md](../filesystem/vfs-api.md)
