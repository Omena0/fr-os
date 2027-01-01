/*
 * fault.c - page faults in the memory of a process.
 *
 * Most of them are no mistake. A page is not there until it is used, and a page that two
 * processes share since a fork() is not writable until one of them writes to it. The area
 * says whether the access is allowed, and not the page table or the error code: those say
 * only how far this has got.
 */
#include <interrupt.h>
#include <io.h>
#include <kstring.h>
#include <mm.h>
#include <pagecache.h>
#include <pmm.h>
#include <task.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

struct address_space *current_mm(void)
{
    struct task *t = current_task();

    if (!t || !t->mm || (read_cr3() & PTE_ADDR_MASK) != t->mm->pgd)
        return NULL;
    return t->mm;
}

static bool is_allowed(const struct vma *v, uint64_t error_code)
{
    if (error_code & PF_WRITE)
        return v->prot & VM_WRITE;
    if (error_code & PF_FETCH)
        return v->prot & VM_EXEC;
    return v->prot & (VM_READ | VM_WRITE | VM_EXEC);    /* the processor knows no less */
}

/* The first use of a page. */
static long map_zero_page(struct address_space *mm, const struct vma *v, virt_addr_t virt)
{
    struct page *page = pmm_alloc_page(GFP_ZERO);

    if (!page)
        return -ENOMEM;
    if (vmm_map_page(mm->pgd, virt, page_to_phys(page), v->prot) == 0)
        return 0;
    page_put(page);
    return -ENOMEM;
}

/* The first write to a page that was shared. The last user can have the page itself. */
static long make_writable(struct address_space *mm, virt_addr_t virt, uint64_t *pte)
{
    struct page *shared = phys_to_page(*pte & PTE_ADDR_MASK);

    if (page_is_shared(shared)) {
        struct page *own = pmm_alloc_page(GFP_KERNEL);

        if (!own)
            return -ENOMEM;
        memcpy(phys_to_virt(page_to_phys(own)), phys_to_virt(page_to_phys(shared)),
               PAGE_SIZE);
        *pte = (*pte & ~PTE_ADDR_MASK) | page_to_phys(own);
        page_put(shared);
    }
    *pte |= PTE_WRITE;
    vmm_tlb_flush_entry(mm->pgd, virt);
    return 0;
}

static long handle_fault(struct address_space *mm, virt_addr_t addr, uint64_t error_code)
{
    virt_addr_t virt = addr & PAGE_MASK;
    const struct vma *v;
    uint64_t *pte;
    u64 flags;
    long rc = 0;

    /* All of the kernel is mapped in every address space, so a fault there is real. */
    if (!mm || virt >= USER_ADDRESS_MAX || (error_code & PF_RESERVED))
        return -EFAULT;

    flags = spinlock_irqsave(&mm->lock);
    v = mm_find_vma(mm, virt);
    if (!v)
        rc = -EFAULT;
    else if (!is_allowed(v, error_code))
        rc = -EACCES;
    else if (!vmm_lookup_page(mm->pgd, virt, NULL, &pte))
        rc = map_zero_page(mm, v, virt);
    else if ((error_code & PF_WRITE) && !(*pte & PTE_WRITE))
        rc = make_writable(mm, virt, pte);
    /* Otherwise another thread was faster. */
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

long mm_handle_fault(struct address_space *mm, virt_addr_t addr, uint64_t error_code)
{
    long rc;

    pagecache_make_free(false);
    do {
        rc = handle_fault(mm, addr, error_code);
    } while (rc == -ENOMEM && pagecache_make_free(true));
    return rc;
}
