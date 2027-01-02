/*
 * vmalloc.c - kernel memory of any size, in windows of addresses of its own: one for
 * everything, such as the kernel stacks, and one for modules.
 *
 * Every page of an area is a frame of its own, so a large allocation needs no large
 * run of free memory. A page without a mapping follows each area: running over the end,
 * or for a stack over the end of the one below, faults.
 */
#include <export.h>
#include <kstring.h>
#include <list.h>
#include <panic.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

struct window {
    virt_addr_t base, end;
    struct list_head areas;     /* by address */
    /* The search for a gap begins after this one, so it does not go through everything
     * that is there each time. */
    struct list_head *last;
};

static struct window common = {
    VMM_VMALLOC_BASE, VMM_VMALLOC_END, LIST_HEAD_INIT(common.areas), &common.areas,
};
static struct window for_modules = {
    VMM_MODULE_BASE, VMM_MODULE_END, LIST_HEAD_INIT(for_modules.areas), &for_modules.areas,
};

struct vm_area {
    struct window *window;
    virt_addr_t start;
    size_t size;                /* without the page after it */
    struct list_head list;      /* on window->areas */
    struct list_head hash;      /* on a bucket, until it is freed */
};

#define HASH_BUCKETS 256u

static struct list_head buckets[HASH_BUCKETS];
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
    struct window *w = area->window;
    virt_addr_t start = w->base;

    for (;;) {
        virt_addr_t end = w->end;

        if (after != &w->areas) {
            struct vm_area *before = list_entry(after, struct vm_area, list);

            start = before->start + before->size + PAGE_SIZE;
        }
        if (after->next != &w->areas)
            end = list_entry(after->next, struct vm_area, list)->start;
        if (end - start >= span) {
            area->start = start;
            list_add(&area->list, after);
            w->last = &area->list;
            return true;
        }
        after = after->next;
        if (after == &w->areas)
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
    if (area->window->last == &area->list)
        area->window->last = area->list.prev;
    list_del(&area->list);
}

static void *allocate(struct window *w, size_t size)
{
    struct vm_area *area;
    bool ok;
    u64 flags;

    if (!size || size > w->end - w->base)
        return NULL;
    area = kmalloc(sizeof(*area));
    if (!area)
        return NULL;
    area->window = w;
    area->size = ALIGN_UP(size, PAGE_SIZE);

    flags = spinlock_irqsave(&lock);
    ok = area_place(area, w->last) || area_place(area, &w->areas);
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

void *vmalloc(size_t size)
{
    return allocate(&common, size);
}
EXPORT_SYMBOL(vmalloc);

void *vmalloc_module(size_t size)
{
    return allocate(&for_modules, size);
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
EXPORT_SYMBOL(vfree);

void *kstack_alloc(size_t size)
{
    void *stack = vmalloc(size);

    /* Nothing of the last owner stays here. It also matters for the speed in an emulator: QEMU
     * makes every write to a page slow while there is code in it that has run, such as that of a
     * program that had the page before, until all of that is overwritten. */
    if (stack)
        memset(stack, 0, size);
    return stack;
}

void kstack_free(void *stack)
{
    vfree(stack);
}
