# Memory Syscalls

The numbers are in `src/include/uapi/syscall.h` and the constants in `src/include/uapi/mman.h`. Both have the values that the kernel uses. How it works is in [virtual-memory.md](../memory/virtual-memory.md).

| Number | Call | What it does |
|---|---|---|
| 32 | `mmap(addr, len, prot, flags, fd, offset)` | Map memory |
| 33 | `munmap(addr, len)` | Remove what is mapped in a range. Nothing there is no error |
| 34 | `mprotect(addr, len, prot)` | Change what is allowed in a range |
| 35 | `brk(end)` | Move the end of the heap. Returns where it is after that |
| 36 | `madvise(addr, len, advice)` | Say how a range will be used |
| 38 | `mremap(addr, old_len, new_len, flags, new_addr)` | Change the length of a mapping, or move it |
| 39 | `mlock(addr, len)` | Keep a range in memory |
| 40 | `munlock(addr, len)` | The opposite |
| 41 | `msync(addr, len, flags)` | Write changes to mapped files to the disk |

Addresses have to be at the start of a page, except for `mlock` and `munlock`. Lengths are rounded up to whole pages.

## `mmap`

| `flags` | Meaning |
|---|---|
| `MAP_PRIVATE` | What is written is a copy that only this process has |
| `MAP_SHARED` | What is written is in the file, and seen by everybody who has it mapped or reads it. Not with `MAP_PRIVATE` |
| `MAP_ANONYMOUS` | Memory with zeroes, and no file. With `MAP_SHARED`, a child shares it |
| `MAP_FIXED` | Exactly at `addr`, instead of what is there |
| `MAP_FIXED_NOREPLACE` | Exactly at `addr`, or `EEXIST` if something is there |

`MAP_STACK`, `MAP_GROWSDOWN`, `MAP_POPULATE` and `MAP_HUGETLB` have no effect.

A file has to be open for reading, and with `O_RDWR` for a shared mapping with `PROT_WRITE` (`EACCES`, also later from `mprotect`). `offset` has to be at the start of a page. Pages behind the end of the file give `SIGBUS`. The mapping keeps the file open after `close`.

| Error | When |
|---|---|
| `ENODEV` | The file is not a regular one. `/dev/zero` works, and is memory with zeroes |
| `EPERM` | `PROT_EXEC`, and the filesystem is mounted with `noexec` |
| `EINVAL` | A shared mapping with `PROT_WRITE` of a file in `/host`, or wrong arguments |

`prot` is `PROT_NONE` or a combination of `PROT_READ`, `PROT_WRITE` and `PROT_EXEC`. `PROT_WRITE` with `PROT_EXEC` is `EINVAL`: a program that generates code writes it first, and then makes it executable with `mprotect`. The processor cannot forbid reading only, so every page that can be used can be read.

## `mremap`

A mapping grows where it is, if there is room. Otherwise it needs `MREMAP_MAYMOVE`, or the result is `ENOMEM`. `MREMAP_FIXED` moves it to `new_addr` and replaces what is there. Pages are moved and not copied. The old range has to be one area with the same protection (`EFAULT`).

## `madvise`

`MADV_DONTNEED` frees the pages, and the next access finds zeroes, or what is in the file. `MADV_NORMAL`, `MADV_RANDOM`, `MADV_SEQUENTIAL` and `MADV_WILLNEED` are accepted and change nothing. Everything else is `EINVAL`.

## `mlock`

Memory of a process is never written to a disk to make room, so a page that is there stays. `mlock` gets all pages of the range, which has to be mapped (`ENOMEM`), and counts them for [`RLIMIT_MEMLOCK`](process-syscalls.md#resource-limits) (`EAGAIN`).

## `msync`

`MS_SYNC` waits until the changes are on the disk. `MS_ASYNC` has nothing to do, because that happens within a few seconds anyway, and neither has `MS_INVALIDATE`: all mappings and `read` use the same pages. A part of the range where nothing is mapped is `ENOMEM`.

## Related Documents

- [process-syscalls.md](process-syscalls.md)
- [file-syscalls.md](file-syscalls.md)
- [memory/virtual-memory.md](../memory/virtual-memory.md)
- [memory/userspace-malloc.md](../memory/userspace-malloc.md)
