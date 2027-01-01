/*
 * memory.c - the address space of a process.
 */
#include <types.h>
#include <mm.h>
#include <process.h>
#include <syscall.h>
#include <uapi/mman.h>
#include "syscalls.h"

/* The most that one brk() adds. */
#define BRK_STEP_MAX (512ULL << 20)

_Static_assert(PROT_READ == VM_READ && PROT_WRITE == VM_WRITE && PROT_EXEC == VM_EXEC,
               "the kernel uses the protection of mmap(2) as it is");

/* Nothing can be written and run at the same time. A program that makes code changes the
 * protection in between. */
static bool prot_valid(u64 prot)
{
    return !(prot & ~(u64)(PROT_READ | PROT_WRITE | PROT_EXEC)) &&
           (prot & (PROT_WRITE | PROT_EXEC)) != (PROT_WRITE | PROT_EXEC);
}

/* Where a range of `len` bytes ends, in whole pages. False if it is not a range. */
static bool range_end(u64 addr, u64 len, u64 *end)
{
    if (!len || (addr & (PAGE_SIZE - 1)) || addr > USER_ADDRESS_MAX ||
        len > USER_ADDRESS_MAX - addr)
        return false;
    *end = ALIGN_UP(addr + len, PAGE_SIZE);
    return true;
}

/* As for Linux, the answer is the break there is now, also if it could not change. */
long sc_brk(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 want = arg0(r), flags;
    long result;

    if (!mm)
        return -ENOMEM;
    flags = spinlock_irqsave(&mm->brk_lock);
    if (want >= mm->start_brk && want < USER_ADDRESS_MAX) {
        want = ALIGN_UP(want, PAGE_SIZE);
        if (want < mm->brk && mm_unmap(mm, want, mm->brk) == 0)
            mm->brk = want;
        else if (want > mm->brk && want - mm->brk <= BRK_STEP_MAX &&
                 mm_map(mm, mm->brk, want - mm->brk, VM_READ | VM_WRITE, VM_NOREPLACE) >= 0)
            mm->brk = want;
    }
    result = (long)mm->brk;
    spinlock_unlock_irqrestore(&mm->brk_lock, flags);
    return result;
}

/* mmap(addr, len, prot, flags, fd, offset) */
long sc_mmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 prot = arg2(r), flags = arg3(r);
    u32 how = flags & MAP_FIXED_NOREPLACE ? VM_NOREPLACE : flags & MAP_FIXED ? VM_FIXED : 0;

    if (!mm)
        return -ENOMEM;
    if (!arg1(r) || !prot_valid(prot))
        return -EINVAL;
    if ((flags & MAP_SHARED) && (flags & MAP_PRIVATE))
        return -EINVAL;
    if (!(flags & MAP_ANONYMOUS))
        return -ENOSYS;
    return mm_map(mm, arg0(r), arg1(r), (u32)prot, how);
}

/* A range where nothing is mapped is no mistake. */
long sc_munmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 end;

    if (!mm || !range_end(arg0(r), arg1(r), &end))
        return -EINVAL;
    return mm_unmap(mm, arg0(r), end);
}

long sc_mprotect(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 end;

    if (!mm || !prot_valid(arg2(r)) || (arg0(r) & (PAGE_SIZE - 1)))
        return -EINVAL;
    if (!arg1(r))
        return 0;
    if (!range_end(arg0(r), arg1(r), &end))
        return -ENOMEM;
    return mm_protect(mm, arg0(r), end, (u32)arg2(r));
}

/* mremap(old_address, old_size, new_size, flags, new_address) */
long sc_mremap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 flags = arg3(r), to = flags & MREMAP_FIXED ? arg4(r) : 0;
    u64 old_end, new_end;

    if (!mm || (flags & ~(u64)(MREMAP_MAYMOVE | MREMAP_FIXED)) ||
        ((flags & MREMAP_FIXED) && (!(flags & MREMAP_MAYMOVE) || !to)))
        return -EINVAL;
    if (!range_end(arg0(r), arg1(r), &old_end) || !range_end(to, arg2(r), &new_end))
        return -EINVAL;
    return mm_remap(mm, arg0(r), old_end - arg0(r), new_end - to, flags & MREMAP_MAYMOVE,
                    to);
}

/* Pages of a process never leave the memory, so there is nothing to lock. */
long sc_mlock(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 start = ALIGN_DOWN(arg0(r), PAGE_SIZE), end;

    if (!mm || !range_end(start, arg1(r) + (arg0(r) - start), &end))
        return -EINVAL;
    return mm_is_mapped(mm, start, end) ? 0 : -ENOMEM;
}

long sc_munlock(struct syscall_regs *r)
{
    return sc_mlock(r);
}

long sc_madvise(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 end;

    if (!mm || !range_end(arg0(r), arg1(r), &end))
        return -EINVAL;
    switch (arg2(r)) {
    case MADV_NORMAL:
    case MADV_RANDOM:
    case MADV_SEQUENTIAL:
    case MADV_WILLNEED:
        return mm_is_mapped(mm, arg0(r), end) ? 0 : -ENOMEM;
    case MADV_DONTNEED:
        return mm_discard(mm, arg0(r), end);
    default:
        return -EINVAL;
    }
}
