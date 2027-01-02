/*
 * user.c - how the kernel gets to the memory of a process.
 *
 * An address from a program is never used as a pointer. Each page is looked up in the page
 * tables of the process, and read and written through the direct map. That happens under
 * mm->lock, so that another thread cannot unmap the page meanwhile.
 */
#include <interrupt.h>
#include <kstring.h>
#include <mm.h>
#include <pagecache.h>
#include <pmm.h>
#include <task.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

bool user_range_ok(struct address_space *mm, u64 addr, size_t len)
{
    return mm && (!len || (addr < USER_ADDRESS_MAX && len <= USER_ADDRESS_MAX - addr));
}

/*
 * Lock the address space with the page of `addr` in it, ready for the access. Returns
 * where the kernel finds the byte, or NULL, without the lock, if the process could not do
 * this either.
 */
static u8 *user_page_lock(struct address_space *mm, u64 addr, bool write, u64 *flags)
{
    uint64_t access = PF_USER | (write ? PF_WRITE : 0);

    while (addr < USER_ADDRESS_MAX) {
        phys_addr_t frame;
        uint64_t *pte;

        *flags = spinlock_irqsave(&mm->lock);
        if (vmm_lookup_page(mm->pgd, addr & PAGE_MASK, &frame, &pte) &&
            (!write || (*pte & PTE_WRITE)))
            return (u8 *)phys_to_virt(frame) + (addr & (PAGE_SIZE - 1));
        spinlock_unlock_irqrestore(&mm->lock, *flags);
        if (mm_handle_fault(mm, addr, access) < 0)
            break;
    }
    return NULL;
}

/* The bytes from `addr` to the end of its page. */
static size_t rest_of_page(u64 addr)
{
    return PAGE_SIZE - (addr & (PAGE_SIZE - 1));
}

/* With `out`, copy from there to the process, and with `in`, from the process. With
 * neither, only make sure that it could be written. */
static long user_access(struct address_space *mm, u64 addr, void *in, const void *out,
                        size_t n)
{
    size_t done = 0;

    if (!user_range_ok(mm, addr, n))
        return -EFAULT;
    while (done < n) {
        size_t part = MIN(n - done, rest_of_page(addr + done));
        u64 flags;
        u8 *page = user_page_lock(mm, addr + done, !in, &flags);

        if (!page)
            return -EFAULT;
        if (in)
            memcpy((u8 *)in + done, page, part);
        else if (out)
            memcpy(page, (const u8 *)out + done, part);
        spinlock_unlock_irqrestore(&mm->lock, flags);
        done += part;
    }
    return (long)done;
}

static struct address_space *own_mm(void)
{
    struct task *t = current_task();

    return t ? t->mm : NULL;
}

long copy_from_user(void *dst, u64 src, size_t n)
{
    return user_access(own_mm(), src, dst, NULL, n);
}

long copy_to_user(u64 dst, const void *src, size_t n)
{
    return user_access(own_mm(), dst, NULL, src, n);
}

long copy_to_mm(struct address_space *mm, u64 dst, const void *src, size_t n)
{
    return user_access(mm, dst, NULL, src, n);
}

long copy_from_mm(struct address_space *mm, void *dst, u64 src, size_t n)
{
    return user_access(mm, src, dst, NULL, n);
}

long user_cmpxchg(u64 addr, u32 *old, u32 value)
{
    u64 flags;
    u32 *word;

    if (addr % sizeof(u32) || !user_range_ok(own_mm(), addr, sizeof(u32)))
        return -EFAULT;
    word = (u32 *)user_page_lock(own_mm(), addr, true, &flags);
    if (!word)
        return -EFAULT;
    __atomic_compare_exchange_n(word, old, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    spinlock_unlock_irqrestore(&own_mm()->lock, flags);
    return 0;
}

long user_write_range_prepare(struct address_space *mm, u64 addr, size_t len)
{
    return user_access(mm, addr, NULL, NULL, len) < 0 ? -EFAULT : 0;
}

long copy_string_from_user(char *dst, u64 src, size_t max)
{
    struct address_space *mm = own_mm();
    size_t done = 0;

    if (!mm || !max)
        return -EFAULT;
    while (done < max) {
        size_t part = MIN(max - done, rest_of_page(src + done)), length;
        u64 flags;
        const u8 *page = user_page_lock(mm, src + done, false, &flags);

        if (!page)
            return -EFAULT;
        for (length = 0; length < part && page[length]; length++)
            dst[done + length] = (char)page[length];
        spinlock_unlock_irqrestore(&mm->lock, flags);
        done += length;
        if (length < part) {
            dst[done] = '\0';
            return (long)done;
        }
    }
    dst[max - 1] = '\0';
    return -ENAMETOOLONG;
}

long mm_fill(struct address_space *mm, virt_addr_t addr, const void *src, size_t len,
             uint32_t prot)
{
    size_t done = 0;

    if (!user_range_ok(mm, addr, len))
        return -EFAULT;
    while (done < len) {
        size_t part = MIN(len - done, rest_of_page(addr + done));
        virt_addr_t virt = (addr + done) & PAGE_MASK;
        phys_addr_t frame;

        if (!vmm_lookup_page(mm->pgd, virt, &frame, NULL)) {
            struct page *page;

            pagecache_make_free(false);
            page = pmm_alloc_page(GFP_ZERO);
            if (!page)
                return -ENOMEM;
            frame = page_to_phys(page);
            if (vmm_map_page(mm->pgd, virt, frame, prot | VM_USER)) {
                page_put(page);
                return -ENOMEM;
            }
        }
        memcpy((u8 *)phys_to_virt(frame) + (addr + done - virt), (const u8 *)src + done,
               part);
        done += part;
    }
    return 0;
}
