# Userspace malloc

## Overview

`malloc`, `calloc`, `realloc`, `reallocarray`, `aligned_alloc`, `posix_memalign`, `free`, `malloc_usable_size` and `malloc_trim` are in `src/libc/src/malloc.c`. All memory comes from `mmap`; `brk` is for programs that want it themselves.

## Blocks, Spans and Regions

| Size | Where |
|---|---|
| up to 16,368 bytes | a block in a **span** of 64 KiB, in which all blocks have the same size |
| up to 2 MiB | a run of several spans |
| more | a mapping of its own, which also starts at a multiple of 64 KiB |

There are 36 sizes of small blocks: multiples of 16 up to 128, and then four sizes from each power of two to the next one. So at most a fifth of a block above 128 bytes is wasted.

Spans are parts of **regions** of 4 MiB. The first span of a region has the header of the region, with one bit for each span that is in use.

Each span, run and mapping starts with a header of 64 bytes. `free` finds it by rounding the address down to 64 KiB, so the blocks themselves have no header, and two blocks of 16 bytes take 32.

## The Cache of a Thread

Each thread has a list of free blocks for each size: up to 64 blocks, and up to 32 KiB or four blocks. `malloc` takes one from there, and `free` puts one there, without a lock. When a list is empty or too long, half of that number of blocks moves at once. This, runs and regions are under one lock, which sleeps with a [futex](../syscalls/ipc-syscalls.md#sys_futex-operations).

When a thread ends, its blocks go back to their spans. `fork` takes the lock first, so the child never gets a heap that another thread was changing.

## Giving Memory Back

- A span without blocks in use goes back to its region, apart from the last one of its size.
- The pages of a run go back to the kernel when it is freed (`MADV_DONTNEED`).
- A region without spans in use is unmapped, apart from the last one.
- `malloc_trim` also empties the cache of this thread, and gives back the pages of all free spans.

## `calloc` and `realloc`

`calloc` does not clear a new mapping, as that is zero already.

`realloc` leaves a block where it is if the new size fits and is at least half of it. A run can grow into free spans behind it, and a mapping grows with `mremap`, which moves pages and does not copy them.

## Aligned Blocks

`aligned_alloc` gets a block that is large enough, and returns an address inside of it. The span remembers that it has such addresses, and only then `free` computes where the block starts.

## Mistakes of Programs

- `free` of a block that is free already ends the program with a message, if the block is still in the cache of the thread or in its span. Free blocks have a mark in their second word, made of their address, so looking for that costs nothing in other cases.
- The same happens for an address that is not from `malloc`, if its span is not one.

More protection than that is described in [hardened-allocator.md](../security/hardened-allocator.md), and does not exist yet.

## Tests

`tests/libc/heap.c` makes random calls on the host, with sanitizers, and checks the contents of all blocks and that nothing is left at the end (`make libc-cases`). The suite "Threads" in `tests/runtime/kernel/test_threads.c` has the cases with several threads.

## Related Documents

- [virtual-memory.md](virtual-memory.md)
- [security/hardened-allocator.md](../security/hardened-allocator.md)
- [syscalls/memory-syscalls.md](../syscalls/memory-syscalls.md)
- [userspace/libc-threading.md](../userspace/libc-threading.md)
