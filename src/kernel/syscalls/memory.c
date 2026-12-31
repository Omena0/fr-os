/*
 * memory.c - the address space of a process.
 */
#include <types.h>
#include <process.h>
#include <syscall.h>
#include <uapi/mman.h>
#include "syscalls.h"

long sc_brk(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 want = arg0(r);
    u64 flags;
    long result;

    if (!mm)
        return -ENOMEM;

    flags = spinlock_irqsave(&mm->brk_lock);
    if (want == 0) {
        result = (long)mm->brk;
        goto out;
    }
    if (want > ~(u64)0 - (PAGE_SIZE - 1)) {
        result = (long)mm->brk;
        goto out;
    }

    want = ALIGN_UP(want, PAGE_SIZE);
    if (want < mm->start_brk) {
        result = (long)mm->brk;
        goto out;
    }

    if (want < mm->brk) {
        int rc = mm_remove_vma(mm, (virt_addr_t)want,
                               (virt_addr_t)mm->brk);
        if (rc < 0) {
            result = (long)mm->brk;
            goto out;
        }
        mm->brk = want;
        result = (long)mm->brk;
        goto out;
    }

    if (want - mm->brk > (512ULL << 20)) {
        result = -ENOMEM;
        goto out;
    }

    {
        int rc = mm_add_vma(mm, (virt_addr_t)mm->brk, (virt_addr_t)want,
                            VM_READ | VM_WRITE | VM_USER, VM_ANON);
        if (rc < 0) {
            result = rc;
            goto out;
        }
    }

    mm->brk = want;
    result = (long)mm->brk;

out:
    spinlock_unlock_irqrestore(&mm->brk_lock, flags);
    return result;
}

long sc_mmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    /* mmap(addr, len, prot, flags, fd, offset) */
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 prot = arg2(r);
    u64 flags = arg3(r);
    virt_addr_t vaddr;
    uint32_t vmprot = VM_USER;
    int rc;

    if (!mm)
        return -ENOMEM;
    if (len == 0 || len > (1ULL << 40))
        return -EINVAL;
    if (prot & ~(u64)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;
    /* W^X enforcement: reject simultaneous write + execute.
     * JITs must use mprotect to toggle between writable and executable. */
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
        return -EINVAL;
    if ((flags & MAP_SHARED) && (flags & MAP_PRIVATE))
        return -EINVAL;
    /* No file descriptor, so only an anonymous mapping is meaningful. A
     * file-backed one would need a filesystem and an offset convention
     * that does not exist yet. */
    if (!(flags & MAP_ANONYMOUS))
        return -ENOSYS;
    UNUSED(arg4(r));

    len = ALIGN_UP(len, PAGE_SIZE);

    if (prot & PROT_READ)
        vmprot |= VM_READ;
    if (prot & PROT_WRITE)
        vmprot |= VM_WRITE;
    if (prot & PROT_EXEC)
        vmprot |= VM_EXEC;

    if (flags & MAP_FIXED) {
        if (addr & (PAGE_SIZE - 1))
            return -EINVAL;
        if (addr + len < addr)
            return -EINVAL;
        vaddr = (virt_addr_t)addr;
        /* MAP_FIXED replaces whatever is there, which is the whole
         * point and also the whole danger. */
        rc = mm_remove_vma(mm, vaddr, vaddr + len);
        if (rc < 0)
            return rc;
    } else {
        vaddr = mm_find_free(mm, len, PAGE_SIZE);
        if (!vaddr)
            return -ENOMEM;
    }

    rc = mm_add_vma(mm, vaddr, vaddr + len, vmprot, VM_ANON);
    if (rc < 0)
        return rc;
    {
        u64 flags = spinlock_irqsave(&mm->lock);
        if (vaddr + len > mm->mmap_next)
            mm->mmap_next = vaddr + len;
        spinlock_unlock_irqrestore(&mm->lock, flags);
    }
    return (long)vaddr;
}

long sc_munmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 end;

    if (!mm)
        return -EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)) ||
        len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;
    end = addr + len;
    {
        u64 flags = spinlock_irqsave(&mm->lock);
        bool valid = mm_find_vma(mm, (virt_addr_t)addr) != NULL;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        if (!valid)
            return -EINVAL;
    }
    return mm_remove_vma(mm, (virt_addr_t)addr, (virt_addr_t)end);
}

long sc_mprotect(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 prot = arg2(r);
    uint32_t vmprot = VM_USER;

    if (!mm)
        return -EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)))
        return -EINVAL;
    if (prot & ~(u64)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
        return -EINVAL;
    if (len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;

    if (prot & PROT_READ)
        vmprot |= VM_READ;
    if (prot & PROT_WRITE)
        vmprot |= VM_WRITE;
    if (prot & PROT_EXEC)
        vmprot |= VM_EXEC;

    return mm_protect_vma(mm, (virt_addr_t)addr,
                          (virt_addr_t)(addr + len), vmprot);
}

long sc_mremap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 old_addr = arg0(r);
    u64 old_size = arg1(r);
    u64 new_size = arg2(r);
    u64 flags = arg3(r);
    int rc;

    if (!mm)
        return -EFAULT;
    if (!old_size || !new_size || (old_addr & (PAGE_SIZE - 1)) ||
        old_addr + old_size < old_addr)
        return -EINVAL;
    if (flags & ~(u64)0x0FU)
        return -EINVAL;

    old_size = ALIGN_UP(old_size, PAGE_SIZE);
    new_size = ALIGN_UP(new_size, PAGE_SIZE);
    if (old_addr + old_size < old_addr || old_addr + new_size < old_addr)
        return -EINVAL;

    u64 irqflags = spinlock_irqsave(&mm->lock);
    struct vma *v = mm_find_vma(mm, (virt_addr_t)old_addr);
    bool valid = v && old_addr >= v->start && old_addr + old_size <= v->end;
    u32 prot = valid ? v->prot : 0;
    u32 vflags = valid ? v->flags : 0;
    spinlock_unlock_irqrestore(&mm->lock, irqflags);
    if (!valid)
        return -EINVAL;

    /* Keep the mapping in place. Shrinking drops only the tail; growing adds
     * an adjacent anonymous range, preserving all existing mapped pages. */
    if (new_size < old_size) {
        rc = mm_remove_vma(mm, (virt_addr_t)(old_addr + new_size),
                           (virt_addr_t)(old_addr + old_size));
        return rc < 0 ? rc : (long)old_addr;
    }
    if (new_size > old_size) {
        rc = mm_add_vma(mm, (virt_addr_t)(old_addr + old_size),
                        (virt_addr_t)(old_addr + new_size), prot, vflags);
        if (rc < 0)
            return rc;
    }
    return (long)old_addr;
}

long sc_mlock(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);

    if (!mm)
        return -EFAULT;
    if (!len || !user_range_ok(mm, addr, len))
        return -EINVAL;
    u64 irqflags = spinlock_irqsave(&mm->lock);
    struct vma *v = mm_find_vma(mm, (virt_addr_t)addr);
    bool valid = v && addr + len >= addr && addr + len <= v->end;
    spinlock_unlock_irqrestore(&mm->lock, irqflags);
    if (!valid)
        return -EINVAL;
    /* mlock is a no-op in this kernel; accept valid user ranges. */
    return 0;
}

long sc_madvise(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    virt_addr_t addr = arg0(r);
    u64 len = arg1(r);
    u64 advice = arg2(r);
    virt_addr_t end;

    if (!mm)
        return -EINVAL;
    if (advice != MADV_NORMAL && advice != MADV_DONTNEED)
        return -EINVAL;
    if (!len || (addr & (PAGE_SIZE - 1)) ||
        len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;

    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;
    end = addr + len;

    if (advice == MADV_DONTNEED)
        return mm_discard_pages(mm, addr, end);

    {
        u64 flags = spinlock_irqsave(&mm->lock);
        struct vma *v = mm_find_vma(mm, addr);
        bool valid = v && end <= v->end;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        return valid ? 0 : -EINVAL;
    }
}
