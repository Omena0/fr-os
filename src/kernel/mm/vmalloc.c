/*
 * vmalloc.c - kernel memory of any size, in a window of addresses of its own, and the
 * kernel stacks.
 *
 * Every page of an area is a frame of its own, so a large allocation needs no large
 * run of free memory. A page without a mapping follows each area: running over the end,
 * or for a stack over the end of the one below, faults.
 */
#include <kstring.h>
#include <list.h>
#include <panic.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

struct vm_area {
    virt_addr_t start;
    size_t size;                /* without the page after it */
    struct list_head list;      /* on `areas` */
    struct list_head hash;      /* on a bucket, until it is freed */
};

#define HASH_BUCKETS 256u

static struct list_head areas = LIST_HEAD_INIT(areas);      /* by address */
static struct list_head buckets[HASH_BUCKETS];
/* The search for a gap begins after this one, so it does not go through everything that
 * is there each time. */
static struct list_head *last_area = &areas;
static spinlock_t lock = SPINLOCK_INIT;

static struct list_head *area_bucket(virt_addr_t start)
{
    struct list_head *bucket = &buckets[(start >> PAGE_SHIFT) % HASH_BUCKETS];

    if (!bucket->next)
        list_init(bucket);
    return bucket;
}

/* Put the area in the first gap after `after` that is large enough. */
static bool area_place(struct vm_area *area, struct list_head *after)
{
    size_t span = area->size + PAGE_SIZE;
    virt_addr_t start = VMM_VMALLOC_BASE;

    for (;;) {
        virt_addr_t end = VMM_VMALLOC_END;

        if (after != &areas) {
            struct vm_area *before = list_entry(after, struct vm_area, list);

            start = before->start + before->size + PAGE_SIZE;
        }
        if (after->next != &areas)
            end = list_entry(after->next, struct vm_area, list)->start;
        if (end - start >= span) {
            area->start = start;
            list_add(&area->list, after);
            last_area = &area->list;
            return true;
        }
        after = after->next;
        if (after == &areas)
            return false;
    }
}

static void area_unmap(const struct vm_area *area, size_t size)
{
    for (size_t off = 0; off < size; off += PAGE_SIZE) {
        phys_addr_t frame = vmm_unmap_page(kernel_pgd, area->start + off);

        pmm_free_pages(phys_to_page(frame), 0);
    }
}

static bool area_map(const struct vm_area *area)
{
    for (size_t off = 0; off < area->size; off += PAGE_SIZE) {
        struct page *page = pmm_alloc_page(GFP_KERNEL);

        if (page && vmm_map_page(kernel_pgd, area->start + off, page_to_phys(page),
                                 VM_READ | VM_WRITE) == 0)
            continue;
        pmm_free_pages(page, 0);
        area_unmap(area, off);
        return false;
    }
    return true;
}

static void area_remove(struct vm_area *area)
{
    if (last_area == &area->list)
        last_area = area->list.prev;
    list_del(&area->list);
}

void *vmalloc(size_t size)
{
    struct vm_area *area;
    bool ok;
    u64 flags;

    if (!size || size > VMM_VMALLOC_END - VMM_VMALLOC_BASE)
        return NULL;
    area = kmalloc(sizeof(*area));
    if (!area)
        return NULL;
    area->size = ALIGN_UP(size, PAGE_SIZE);

    flags = spinlock_irqsave(&lock);
    ok = area_place(area, last_area) || area_place(area, &areas);
    if (ok && !area_map(area)) {
        area_remove(area);
        ok = false;
    }
    if (ok)
        list_add(&area->hash, area_bucket(area->start));
    spinlock_unlock_irqrestore(&lock, flags);
    if (!ok) {
        kfree(area, sizeof(*area));
        return NULL;
    }
    return (void *)(uintptr_t)area->start;
}

void vfree(void *addr)
{
    virt_addr_t start = (virt_addr_t)(uintptr_t)addr;
    struct vm_area *area, *found = NULL;
    u64 flags;

    if (!addr)
        return;
    flags = spinlock_irqsave(&lock);
    list_for_each_entry(area, area_bucket(start), hash) {
        if (area->start == start) {
            found = area;
            break;
        }
    }
    if (found) {
        /* The addresses stay taken until nothing is mapped there any more. */
        list_del(&found->hash);
        area_unmap(found, found->size);
        area_remove(found);
    }
    spinlock_unlock_irqrestore(&lock, flags);
    if (!found)
        panic("vfree: nothing was allocated at %p", addr);
    kfree(found, sizeof(*found));
}

void *kstack_alloc(size_t size)
{
    return vmalloc(size);
}

void kstack_free(void *stack)
{
    vfree(stack);
}
