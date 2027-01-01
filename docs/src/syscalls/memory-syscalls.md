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

Addresses have to be at the start of a page, except for `mlock` and `munlock`. Lengths are rounded up to whole pages.

## `mmap`

| `flags` | Meaning |
|---|---|
| `MAP_PRIVATE`, `MAP_SHARED` | Not both. They are the same for now, see below |
| `MAP_ANONYMOUS` | Memory with zeroes. Required, because files cannot be mapped yet |
| `MAP_FIXED` | Exactly at `addr`, instead of what is there |
| `MAP_FIXED_NOREPLACE` | Exactly at `addr`, or `EEXIST` if something is there |

`MAP_STACK`, `MAP_GROWSDOWN`, `MAP_POPULATE` and `MAP_HUGETLB` have no effect. A child gets a copy of `MAP_SHARED` memory and does not share it.

`prot` is `PROT_NONE` or a combination of `PROT_READ`, `PROT_WRITE` and `PROT_EXEC`. `PROT_WRITE` with `PROT_EXEC` is `EINVAL`: a program that generates code writes it first, and then makes it executable with `mprotect`. The processor cannot forbid reading only, so every page that can be used can be read.

## `mremap`

A mapping grows where it is, if there is room. Otherwise it needs `MREMAP_MAYMOVE`, or the result is `ENOMEM`. `MREMAP_FIXED` moves it to `new_addr` and replaces what is there. Pages are moved and not copied. The old range has to be one area with the same protection (`EFAULT`).

## `madvise`

`MADV_DONTNEED` frees the pages, and the next access finds zeroes. `MADV_NORMAL`, `MADV_RANDOM`, `MADV_SEQUENTIAL` and `MADV_WILLNEED` are accepted and change nothing. Everything else is `EINVAL`.

## `mlock`

Memory of a process is never written to a disk to make room, so there is nothing to lock. The calls only check that the range is mapped (`ENOMEM`).

## Related Documents

- [process-syscalls.md](process-syscalls.md)
- [file-syscalls.md](file-syscalls.md)
- [memory/virtual-memory.md](../memory/virtual-memory.md)
- [memory/userspace-malloc.md](../memory/userspace-malloc.md)
