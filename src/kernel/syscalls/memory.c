/*
 * memory.c - the address space of a process.
 */
#include <types.h>
#include <filemap.h>
#include <interrupt.h>
#include <mm.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <uapi/mman.h>
#include <uapi/mount.h>
#include <vfs.h>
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

/* Whether the file can be mapped in this way. */
static int may_map(const struct file *f, u64 prot, bool shared)
{
    u32 access = f->f_flags & O_ACCMODE;

    if (access == O_WRONLY || (shared && (prot & PROT_WRITE) && access != O_RDWR))
        return -EACCES;
    if ((prot & PROT_EXEC) && vfs_file_is_fs(f) && (f->path.mnt->mnt_flags & MS_NOEXEC))
        return -EPERM;
    return f->ops->mmap ? 0 : -ENODEV;
}

/* What mmap(2) maps: a file with a reference, or NULL for private memory. */
static int mapped_file(int fd, u64 len, u64 prot, u64 flags, struct file **out)
{
    bool shared = flags & MAP_SHARED;
    struct file *f;
    int rc;

    *out = NULL;
    if (flags & MAP_ANONYMOUS)
        return shared ? vfs_memory_file("dev/zero", ALIGN_UP(len, PAGE_SIZE), out) : 0;
    f = fd_get(current_task(), fd);
    if (!f)
        return -EBADF;
    rc = may_map(f, prot, shared);
    if (rc == 0)
        rc = f->ops->mmap(f, ALIGN_UP(len, PAGE_SIZE), shared, out);
    file_put(f);
    return rc;
}

/* mmap(addr, len, prot, flags, fd, offset) */
long sc_mmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 len = arg1(r), prot = arg2(r), flags = arg3(r), offset = arg5(r);
    u32 how = flags & MAP_FIXED_NOREPLACE ? VM_NOREPLACE : flags & MAP_FIXED ? VM_FIXED : 0;
    struct file *file;
    long rc;

    if (!mm)
        return -ENOMEM;
    if (!len || !prot_valid(prot) || (offset & (PAGE_SIZE - 1)))
        return -EINVAL;
    if ((flags & MAP_SHARED) && (flags & MAP_PRIVATE))
        return -EINVAL;
    if (len > USER_ADDRESS_MAX)
        return -ENOMEM;
    if (offset + len + PAGE_SIZE < offset)
        return -EOVERFLOW;
    rc = mapped_file((int)arg4(r), len, prot, flags, &file);
    if (rc < 0)
        return rc;
    if (file && (flags & MAP_SHARED))
        how |= VM_SHARED;
    if ((how & VM_SHARED) && (prot & PROT_WRITE) && !filemap_can_write(file))
        rc = -EINVAL;           /* the filesystem has nothing for it */
    if (rc == 0)
        rc = mm_map_file(mm, arg0(r), len, (u32)prot, how, file,
                         flags & MAP_ANONYMOUS ? 0 : offset);
    file_put(file);             /* the mapping has its own reference */
    return rc;
}

/* msync(addr, len, flags). Without MS_SYNC there is nothing to do: what is written gets to
 * the disk soon, and everybody sees the same pages. */
long sc_msync(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 flags = arg2(r), end;

    if (!mm || (flags & ~(u64)(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) ||
        ((flags & MS_ASYNC) && (flags & MS_SYNC)) || (arg0(r) & (PAGE_SIZE - 1)))
        return -EINVAL;
    if (!arg1(r))
        return 0;
    if (!range_end(arg0(r), arg1(r), &end))
        return -ENOMEM;
    if (!(flags & MS_SYNC))
        return mm_is_mapped(mm, arg0(r), end) ? 0 : -ENOMEM;
    return mm_sync(mm, arg0(r), end);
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

static long set_locked(struct syscall_regs *r, bool locked, u64 *start, u64 *end)
{
    struct address_space *mm = syscall_user_mm();

    *start = *end = ALIGN_DOWN(arg0(r), PAGE_SIZE);
    if (!mm)
        return -EINVAL;
    if (!arg1(r))
        return 0;
    if (!range_end(*start, arg1(r) + (arg0(r) - *start), end))
        return -EINVAL;
    return mm_set_locked(mm, *start, *end, locked);
}

/* Pages of a process never leave the memory, so all there is to do is to get them. */
long sc_mlock(struct syscall_regs *r)
{
    u64 start, end;
    long rc = set_locked(r, true, &start, &end);

    for (u64 page = start; rc == 0 && page < end; page += PAGE_SIZE) {
        /* With a write, or the first one would have to get another page. */
        rc = mm_handle_fault(current_mm(), page, PF_WRITE);
        if (rc == -EACCES)
            rc = mm_handle_fault(current_mm(), page, 0);
        if (rc == -EACCES)
            rc = 0;             /* there is no access at all */
        if (rc == -ENOMEM)
            rc = -EAGAIN;
        if (signal_has_unblocked_action(current_task()))
            break;
    }
    return rc == -ENXIO ? -ENOMEM : rc;
}

long sc_munlock(struct syscall_regs *r)
{
    u64 start, end;

    return set_locked(r, false, &start, &end);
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
