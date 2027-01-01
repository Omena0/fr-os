# Virtual Memory Manager

## Overview

The virtual memory manager gives each process its address space, handles page faults, and provides `mmap`, `munmap`, `mprotect`, `mremap`, `madvise` and `brk`[^intel-sdm-vol3a][^amd-apm-vol2].

| File | Subject |
|---|---|
| `src/kernel/mm/mm.c` | Address spaces, and the areas inside them |
| `src/kernel/mm/fault.c` | Page faults |
| `src/kernel/mm/user.c` | How the kernel reads and writes the memory of a process |
| `src/kernel/mm/vmm.c` | Page tables |
| `src/kernel/mm/vmalloc.c` | Kernel memory with its own addresses, and kernel stacks |

`src/kernel/include/mm.h` describes the first three, and `vmm.h` the others.

## Areas

An address space (`struct address_space`) is a list of areas and a tree of page tables. Threads share it. An area (`struct vma`) is a range of addresses with the same protection. It says what the process may do there; the page tables only say what is there now.

- Areas are in order of their address and never overlap.
- Neighbours that are alike are joined into one.
- An operation on a range first splits the areas at both ends of it. After that it deals with whole areas only, so a range can begin and end anywhere, and go over several areas.

A lookup goes through the list, so its time depends on the number of areas. Programs have a few dozen at most. If this ever shows in a profile, a tree can go behind `mm_find_vma()` and `vma_at_or_after()` without a change anywhere else.

`mm->lock` covers the list and the page tables. Page faults need it too, so interrupts are off while it is held, and nothing sleeps under it.

## Boot Order

Virtual memory is initialised **before** physical memory, and the order is forced
rather than chosen:

1. `vmm_init()` — builds the direct map, the kernel window, and the kernel PML4.
2. `vmm_switch_to_kernel_pgd()` — replaces the bootloader's tables. `phys_to_virt()` resolves from here on.
3. `pmm_init()` — places its bitmaps and page array through `phys_to_virt()`.

`pmm_init()` cannot come first: it dereferences `PHYS_DIRECT_MAP + phys` for its
metadata, and that address does not resolve until the direct map exists. Running
the other way round faults on the first `memset` of the page array, before
anything has printed a character.

`vmm_init()` needs no allocator, which is what breaks the apparent circularity.
Its first page tables come from a static pool inside the kernel image, which the
bootloader's identity mapping already covers. The pool is physically inside the
image, so `pmm_reserve_range()` on the low megabyte keeps it out of the buddy
allocator permanently.

The kernel window is an **identity map with 4 KiB pages**, not 2 MiB. The image
shares 2 MiB boundaries with ordinary allocatable memory, so a 2 MiB mapping there
would make physical 1–16 MiB writable through the kernel window, and a stray
store would corrupt a buddy block the allocator believes is free. The direct map
uses 1 GiB or 2 MiB pages, where no such hazard exists.

## Mapping

`mm_map()` only adds an area. It does not get any memory. Without `MAP_FIXED` the address is a hint: it is used if the range is free. Otherwise the search starts after the last range that was given out, and starts again from `mmap_base` when it gets to the stack.

`MAP_FIXED` replaces what is in the range. `MAP_FIXED_NOREPLACE` fails with `EEXIST` instead. Nothing can be writable and executable at the same time.

## Files and Shared Memory

An area can be a part of a file (`vma.file`, `vma.offset`). `src/kernel/mm/filemap.c` connects it to the [page cache](../filesystem/page-cache.md): a process gets the cached pages themselves, so there is only one copy, and `read` and `write` use it too.

- **Private.** The page is never writable. The first write makes a copy, as after a `fork`.
- **Shared.** The first write calls `inode_ops.make_writable`, which reserves a place on the disk, and the page is dirty. Before it is written back, all processes lose the permission to write to it. So the next write is noticed again.
- **A file gets shorter.** All processes lose the pages behind the new end. The next access is `SIGBUS`. A copy that a private mapping has made of such a page is lost only if the page was in the cache too.

To take pages away, the kernel looks through all address spaces. It does that only for pages that have more users than the cache.

Memory that is shared without a file (`MAP_SHARED | MAP_ANONYMOUS`) is a file without a name on a ramfs that is not mounted (`vfs_memory_file()`). Futexes work between processes: a word in shared memory is known by its place in the file (`mm_word_at()`).

A page fault in a file takes `vfs_lock()`, and only then `mm->lock`.

## Page Faults

A page fault (`#PF`, vector 14)[^intel-sdm-interrupts] goes to `mm_handle_fault()`, which looks at the area first:

1. There is none, or it does not allow the access: the process gets `SIGSEGV`.
2. No page is there: map a page of zeroes.
3. It is a write, and the page is write-protected although the area is writable: the page is shared. Make a copy, or use the page itself if nobody else has it any more.

The kernel copies from and to a process with `copy_from_user()` and `copy_to_user()`. They go through the page tables and call `mm_handle_fault()` for what is missing. A system call therefore works with a page that was never touched or is shared, just as the program would.

## Fork

`mm_fork()` copies the areas and the page tables, but not the pages. Both processes get them without write permission, and each page counts its users (`page_get()`, `page_put()`). The first write to a page makes the copy, so `fork` and then `execve` copies only what was written between them.

## TLB Shootdown

*Not implemented. This is the plan for when a second CPU exists.*

When a page table entry is modified (unmapped, permission changed), all CPUs that may have the old entry in their TLB must be notified. This is done via TLB shootdown IPIs[^intel-sdm-vol3a][^amd-apm-vol2]:

1. Modify the page table entry.
2. Flush the local TLB for the affected address (`invlpg`).
3. Send TLB shootdown IPI (vector 240) to all CPUs sharing this address space.
4. Each receiving CPU executes `invlpg` for the affected address.
5. The originating CPU waits (via per-CPU ack counter) until all CPUs have flushed.

Shootdown is batched: multiple address invalidations are collected and sent in a single IPI when possible.

## `brk`

`brk(new)` moves the end of the heap, rounded up to a page. The heap is an ordinary area. As in Linux, the result is the end of the heap after the call, so a program sees that it failed when that is not what it asked for. It fails if something else is mapped in the way.

## Related Documents

- [physical-allocator.md](physical-allocator.md)
- [slab-allocator.md](slab-allocator.md)
- [userspace-malloc.md](userspace-malloc.md)
- [huge-pages.md](huge-pages.md)
- [security/aslr.md](../security/aslr.md)

[intel-sdm-vol3a]: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html#vol3a "Intel SDM Volume 3A: System Programming Guide, Part 1"
[intel-sdm-interrupts]: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html#vol3a "Intel SDM Volume 3A: Interrupts and Exceptions"
[amd-apm-vol2]: https://www.amd.com/en/developer/architecture-programmer-manuals.html "AMD64 Architecture Programmer's Manual Volume 2"
[linux-mm]: https://www.kernel.org/doc/html/latest/core-api/memory-allocation.html "Linux Kernel Memory Management API"
