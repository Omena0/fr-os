/*
 * mm.c - address spaces, and the areas (VMAs) inside them.
 *
 * The areas say what an address space means, and the page tables what is there now. An
 * area is a promise that a range belongs to the process. A page gets there when it is
 * used for the first time (fault.c), so a stack of 8 MiB costs what was touched of it. An
 * area can be a part of a file (filemap.c).
 *
 * The areas are in a list by address, and do not overlap. Neighbours that are alike are
 * one area. An operation on a range first splits the areas at its ends, and then has to
 * do with whole ones only.
 *
 * mm->lock covers the list and the page tables. It is taken with interrupts off, because
 * page faults need it too, and nothing sleeps under it.
 */
#include <cred.h>
#include <filemap.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <limits.h>
#include <list.h>
#include <mm.h>
#include <pagecache.h>
#include <pmm.h>
#include <process.h>
#include <spinlock.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

/* Where the heap begins without a program. The loader moves it behind the program. */
#define BRK_BASE    0x0000100000000000ULL

/* mmap gives out addresses from here up to the stack. */
#define MMAP_BASE   0x0000200000000000ULL
#define MMAP_END    (USER_STACK_TOP - USER_STACK_MAX)

/* ----------------------------------------------------------------- areas ---- */

/* If this is the last user of a file, that can write to the disk. So not under a lock. */
static void vma_free(struct vma *v)
{
    if (!v)
        return;
    file_put(v->file);
    kfree(v, sizeof(*v));
}

static void vma_free_list(struct list_head *list)
{
    struct vma *v, *next;

    list_for_each_entry_safe(v, next, list, list)
        vma_free(v);
}

/* A copy that is in no list. */
static struct vma *vma_copy(const struct vma *v)
{
    struct vma *copy = kmalloc(sizeof(*copy));

    if (!copy)
        return NULL;
    *copy = *v;
    if (copy->file)
        file_get(copy->file);
    return copy;
}

struct vma *mm_vma_from(struct address_space *mm, virt_addr_t addr)
{
    struct vma *v;

    list_for_each_entry(v, &mm->vma_list, list)
        if (v->end > addr)
            return v;
    return NULL;
}

struct vma *mm_find_vma(struct address_space *mm, virt_addr_t addr)
{
    struct vma *v = mm ? mm_vma_from(mm, addr) : NULL;

    return v && v->start <= addr ? v : NULL;
}

static struct vma *vma_next(struct address_space *mm, const struct vma *v)
{
    return v->list.next == &mm->vma_list ? NULL
                                         : list_entry(v->list.next, struct vma, list);
}

/* Make `addr` the end of one area and the start of the next, if it is inside of one. */
static int vma_split(struct address_space *mm, virt_addr_t addr)
{
    struct vma *v = mm_find_vma(mm, addr), *upper;

    if (!v || v->start == addr)
        return 0;
    upper = vma_copy(v);
    if (!upper)
        return -ENOMEM;
    upper->offset = v->file ? vma_file_offset(v, addr) : 0;
    upper->start = addr;
    v->end = addr;
    list_add(&upper->list, &v->list);
    return 0;
}

static int vma_split_range(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    int rc = vma_split(mm, start);

    return rc < 0 ? rc : vma_split(mm, end);
}

/* Make one area of `v` and the one after it, if they are alike. */
static void vma_join_next(struct address_space *mm, struct vma *v)
{
    struct vma *next = vma_next(mm, v);

    if (!next || next->start != v->end || next->prot != v->prot ||
        next->flags != v->flags || next->file != v->file ||
        (v->file && next->offset != vma_file_offset(v, v->end)))
        return;
    v->end = next->end;
    list_del(&next->list);
    vma_free(next);             /* `v` has the file too, so it is not the last user */
}

/* The same for all in a range that changed, and its neighbours. */
static void join_range(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    struct vma *v = mm_find_vma(mm, end - 1);

    /* Backwards, because joining removes the later one. */
    for (;;) {
        struct list_head *before = v->list.prev;

        vma_join_next(mm, v);
        if (before == &mm->vma_list || v->start < start)
            return;
        v = list_entry(before, struct vma, list);
    }
}

/* Put `v` in its place. Nothing may be there. */
static void vma_insert(struct address_space *mm, struct vma *v)
{
    struct vma *after = mm_vma_from(mm, v->start);

    list_add_tail(&v->list, after ? &after->list : &mm->vma_list);
    vma_join_next(mm, v);
    if (v->list.prev != &mm->vma_list)
        vma_join_next(mm, list_entry(v->list.prev, struct vma, list));
}

int mm_map_page(struct address_space *mm, virt_addr_t virt, phys_addr_t phys, uint32_t prot)
{
    int rc = vmm_map_page(mm->pgd, virt, phys, prot);

    if (rc == 0) {
        mm->resident++;
        mm->resident_peak = MAX(mm->resident_peak, mm->resident);
    }
    return rc;
}

void mm_unmap_pages(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    mm->resident -= vmm_unmap_range(mm->pgd, start, end);
}

/* Take everything in a range out. The areas go to `gone`, for after the lock. */
static int range_clear(struct address_space *mm, virt_addr_t start, virt_addr_t end,
                       struct list_head *gone)
{
    struct vma *v, *next;
    int rc = vma_split_range(mm, start, end);

    if (rc < 0)
        return rc;
    for (v = mm_vma_from(mm, start); v && v->start < end; v = next) {
        next = vma_next(mm, v);
        list_del(&v->list);
        list_add_tail(&v->list, gone);
    }
    mm_unmap_pages(mm, start, end);
    return 0;
}

/* ---------------------------------------------------------------- limits ---- */

/* Whether such an area is one of those that a limit is about. */
static bool limit_counts(int resource, uint32_t prot, uint32_t flags)
{
    switch (resource) {
    case RLIMIT_DATA:    return (prot & VM_WRITE) && !(flags & (VM_SHARED | VM_STACK));
    case RLIMIT_MEMLOCK: return (flags & VM_LOCKED) && !capable(CAP_IPC_LOCK);
    default:             return true;
    }
}

/* Whether `more` bytes of such an area fit, when those from `start` to `end` are gone. */
static bool limit_allows(struct address_space *mm, int resource, u64 more, uint32_t prot,
                         uint32_t flags, virt_addr_t start, virt_addr_t end)
{
    u64 limit = limit_of(current_task(), resource), sum = more;
    const struct vma *v;

    if (limit == RLIM_INFINITY || !limit_counts(resource, prot, flags))
        return true;
    list_for_each_entry(v, &mm->vma_list, list) {
        virt_addr_t from = MAX(v->start, start), to = MIN(v->end, end);

        if (limit_counts(resource, v->prot, v->flags))
            sum += v->end - v->start - (from < to ? to - from : 0);
    }
    return sum <= limit;
}

static int check_limits(struct address_space *mm, u64 more, uint32_t prot, uint32_t flags,
                        virt_addr_t start, virt_addr_t end)
{
    if (!limit_allows(mm, RLIMIT_AS, more, prot, flags, start, end) ||
        !limit_allows(mm, RLIMIT_DATA, more, prot, flags, start, end))
        return -ENOMEM;
    return limit_allows(mm, RLIMIT_MEMLOCK, more, prot, flags, start, end) ? 0 : -EAGAIN;
}

/* Whether every page of the range is in an area. */
static bool range_is_mapped(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    for (struct vma *v = mm_vma_from(mm, start); v && v->start <= start;
         v = vma_next(mm, v)) {
        start = v->end;
        if (start >= end)
            return true;
    }
    return false;
}

static bool range_valid(virt_addr_t start, virt_addr_t end)
{
    return start < end && end <= USER_ADDRESS_MAX && IS_ALIGNED(start, PAGE_SIZE) &&
           IS_ALIGNED(end, PAGE_SIZE);
}

/* ---------------------------------------------------------- address spaces --- */

/*
 * The entries of the top level that every address space has in common with the kernel:
 * the direct map, vmalloc with the device registers, and the kernel image. The tables
 * below are the same ones, so what the kernel maps later is there as well. For that the
 * entries have to exist before the first copy is made.
 */
static const unsigned shared_entries[] = {
    PML4_ENTRY_OF(PHYS_DIRECT_MAP), PML4_ENTRY_OF(VMM_VMALLOC_BASE),
    PML4_ENTRY_OF(KERNEL_VIRT_BASE),
};

static int share_kernel_half(phys_addr_t pgd)
{
    uint64_t *kernel = phys_to_virt(kernel_pgd), *own = phys_to_virt(pgd);

    for (size_t i = 0; i < ARRAY_SIZE(shared_entries); i++) {
        uint64_t *entry = &kernel[shared_entries[i]];

        if (!(*entry & PTE_PRESENT)) {
            phys_addr_t table = pt_alloc();

            if (!table)
                return -ENOMEM;
            *entry = table | PTE_PRESENT | PTE_WRITE;
        }
        own[shared_entries[i]] = *entry;
    }
    return 0;
}

struct address_space *mm_create(void)
{
    struct address_space *mm = kmalloc_zeroed(sizeof(*mm));

    if (!mm)
        return NULL;
    mm->pgd = pt_alloc();
    if (!mm->pgd || share_kernel_half(mm->pgd) < 0) {
        if (mm->pgd)
            pt_free(mm->pgd);
        kfree(mm, sizeof(*mm));
        return NULL;
    }
    spinlock_init(&mm->lock);
    spinlock_init(&mm->brk_lock);
    list_init(&mm->vma_list);
    mm->start_brk = mm->brk = BRK_BASE;
    mm->stack_top = USER_STACK_TOP;
    mm->mmap_base = mm->mmap_next = MMAP_BASE;
    mm->refcount = 1;
    filemap_add_mm(mm);
    return mm;
}

void mm_get(struct address_space *mm)
{
    __atomic_add_fetch(&mm->refcount, 1, __ATOMIC_RELAXED);
}

/* The last user is gone, and no processor runs on the page tables any more. */
void mm_put(struct address_space *mm)
{
    if (!mm || __atomic_sub_fetch(&mm->refcount, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    filemap_remove_mm(mm);
    vmm_unmap_range(mm->pgd, 0, USER_ADDRESS_MAX);
    pt_free(mm->pgd);
    vma_free_list(&mm->vma_list);
    if (mm->exe)
        file_put(mm->exe);
    kfree(mm, sizeof(*mm));
}

static int copy_areas(struct address_space *to, struct address_space *from)
{
    struct vma *v;

    list_for_each_entry(v, &from->vma_list, list) {
        struct vma *copy = vma_copy(v);
        int rc;

        if (!copy)
            return -ENOMEM;
        copy->flags &= ~VM_LOCKED;
        list_add_tail(&copy->list, &to->vma_list);
        rc = vmm_share_range(to->pgd, from->pgd, v->start, v->end);
        if (rc < 0)
            return rc;
    }
    return 0;
}

struct address_space *mm_fork(struct address_space *from)
{
    struct address_space *to;
    u64 flags;
    int rc;

    pagecache_make_free(false);
    to = mm_create();
    if (!to)
        return NULL;
    flags = spinlock_irqsave(&from->lock);
    rc = copy_areas(to, from);
    to->start_code = from->start_code;
    to->end_code = from->end_code;
    to->start_data = from->start_data;
    to->end_data = from->end_data;
    to->start_brk = from->start_brk;
    to->brk = from->brk;
    to->stack_top = from->stack_top;
    to->arg_start = from->arg_start;
    to->arg_end = from->arg_end;
    to->env_start = from->env_start;
    to->env_end = from->env_end;
    to->exe = from->exe;
    if (to->exe)
        file_get(to->exe);
    to->mmap_base = from->mmap_base;
    to->mmap_next = from->mmap_next;
    to->resident = to->resident_peak = from->resident;
    spinlock_unlock_irqrestore(&from->lock, flags);
    if (rc < 0) {
        mm_put(to);
        return NULL;
    }
    return to;
}

void mm_get_usage(struct address_space *mm, struct mm_usage *out)
{
    u64 flags = spinlock_irqsave(&mm->lock);
    struct vma *v;

    *out = (struct mm_usage){
        .resident = mm->resident, .resident_peak = mm->resident_peak,
    };
    list_for_each_entry(v, &mm->vma_list, list) {
        u64 pages = (v->end - v->start) / PAGE_SIZE;

        out->mapped += pages;
        if (v->flags & VM_SHARED)
            out->shared += vmm_count_range(mm->pgd, v->start, v->end);
        out->code += v->prot & VM_EXEC ? pages : 0;
        out->locked += v->flags & VM_LOCKED ? pages : 0;
        out->data += limit_counts(RLIMIT_DATA, v->prot, v->flags) ? pages : 0;
    }
    spinlock_unlock_irqrestore(&mm->lock, flags);
}

/* ------------------------------------------------- operations on a range ----- */

/* A free range of `len` bytes, or 0. The search goes on after what it found last time,
 * and begins again when it gets to the end. */
static virt_addr_t find_free(struct address_space *mm, size_t len)
{
    virt_addr_t from[] = { mm->mmap_next, mm->mmap_base };

    for (size_t i = 0; i < ARRAY_SIZE(from); i++) {
        virt_addr_t start = MAX(from[i], mm->mmap_base);

        for (struct vma *v = mm_vma_from(mm, start); v && v->start < start + len;
             v = vma_next(mm, v))
            start = v->end;
        if (start < MMAP_END && len <= MMAP_END - start)
            return start;
    }
    return 0;
}

long mm_map_file(struct address_space *mm, virt_addr_t addr, size_t len, uint32_t prot,
                 uint32_t flags, struct file *file, u64 offset)
{
    struct list_head gone = LIST_HEAD_INIT(gone);
    bool fixed = flags & (VM_FIXED | VM_NOREPLACE);
    struct vma *v, *there;
    u64 irq;
    long rc = 0;

    if (!len || len > USER_ADDRESS_MAX)
        return -ENOMEM;
    len = ALIGN_UP(len, PAGE_SIZE);
    if (!range_valid(addr, addr + len)) {
        if (fixed)
            return addr & (PAGE_SIZE - 1) ? -EINVAL : -ENOMEM;
        addr = 0;
    }
    v = kmalloc_zeroed(sizeof(*v));
    if (!v)
        return -ENOMEM;

    irq = spinlock_irqsave(&mm->lock);
    there = mm_vma_from(mm, addr);
    if (there && there->start < addr + len) {
        if (flags & VM_NOREPLACE)
            rc = -EEXIST;
        else if (!fixed)
            addr = 0;
    }
    if (rc == 0)
        rc = check_limits(mm, len, prot, flags, addr, fixed ? addr + len : addr);
    if (rc == 0 && fixed)
        rc = range_clear(mm, addr, addr + len, &gone);
    if (rc == 0 && !fixed && !addr) {
        addr = find_free(mm, len);
        if (addr)
            mm->mmap_next = addr + len;
        else
            rc = -ENOMEM;
    }
    if (rc == 0) {
        v->start = addr;
        v->end = addr + len;
        v->prot = prot | VM_USER;
        v->flags = flags & ~(uint32_t)(VM_FIXED | VM_NOREPLACE);
        if (file) {
            file_get(file);
            v->file = file;
            v->offset = offset;
        }
        vma_insert(mm, v);
    }
    spinlock_unlock_irqrestore(&mm->lock, irq);
    vma_free_list(&gone);
    if (rc < 0) {
        kfree(v, sizeof(*v));
        return rc;
    }
    return (long)addr;
}

long mm_map(struct address_space *mm, virt_addr_t addr, size_t len, uint32_t prot,
            uint32_t flags)
{
    return mm_map_file(mm, addr, len, prot, flags, NULL, 0);
}

int mm_unmap(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    struct list_head gone = LIST_HEAD_INIT(gone);
    u64 flags;
    int rc;

    if (!range_valid(start, end))
        return -EINVAL;
    flags = spinlock_irqsave(&mm->lock);
    rc = range_clear(mm, start, end, &gone);
    spinlock_unlock_irqrestore(&mm->lock, flags);
    vma_free_list(&gone);
    return rc;
}

/* Whether everything in the range may have this protection. */
static bool range_may_have(struct address_space *mm, virt_addr_t start, virt_addr_t end,
                           uint32_t prot)
{
    if (!(prot & VM_WRITE))
        return true;
    for (struct vma *v = mm_vma_from(mm, start); v && v->start < end; v = vma_next(mm, v))
        if ((v->flags & VM_SHARED) && !filemap_can_write(v->file))
            return false;
    return true;
}

int mm_protect(struct address_space *mm, virt_addr_t start, virt_addr_t end, uint32_t prot)
{
    u64 flags;
    int rc = 0;

    if (!range_valid(start, end))
        return end > USER_ADDRESS_MAX ? -ENOMEM : -EINVAL;
    flags = spinlock_irqsave(&mm->lock);
    if (!range_is_mapped(mm, start, end))
        rc = -ENOMEM;
    else if (!range_may_have(mm, start, end, prot))
        rc = -EACCES;
    if (rc == 0)
        rc = check_limits(mm, end - start, prot, mm_find_vma(mm, start)->flags, start, end);
    if (rc == 0)
        rc = vma_split_range(mm, start, end);
    if (rc == 0) {
        struct vma *v;

        for (v = mm_vma_from(mm, start); v && v->start < end; v = vma_next(mm, v))
            v->prot = prot | VM_USER;
        vmm_protect_range(mm->pgd, start, end, prot | VM_USER);
        join_range(mm, start, end);
    }
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

int mm_discard(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    u64 flags;
    int rc = -ENOMEM;

    if (!range_valid(start, end))
        return -EINVAL;
    flags = spinlock_irqsave(&mm->lock);
    if (range_is_mapped(mm, start, end)) {
        mm_unmap_pages(mm, start, end);
        rc = 0;
    }
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

bool mm_is_mapped(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    u64 flags = spinlock_irqsave(&mm->lock);
    bool mapped = range_is_mapped(mm, start, end);

    spinlock_unlock_irqrestore(&mm->lock, flags);
    return mapped;
}

int mm_set_locked(struct address_space *mm, virt_addr_t start, virt_addr_t end, bool locked)
{
    struct vma *v;
    u64 flags;
    int rc;

    if (!range_valid(start, end))
        return -EINVAL;
    flags = spinlock_irqsave(&mm->lock);
    rc = range_is_mapped(mm, start, end) ? 0 : -ENOMEM;
    if (rc == 0 && locked &&
        !limit_allows(mm, RLIMIT_MEMLOCK, end - start, 0, VM_LOCKED, start, end))
        rc = -EAGAIN;
    if (rc == 0)
        rc = vma_split_range(mm, start, end);
    if (rc == 0) {
        for (v = mm_vma_from(mm, start); v && v->start < end; v = vma_next(mm, v))
            v->flags = locked ? v->flags | VM_LOCKED : v->flags & ~VM_LOCKED;
        join_range(mm, start, end);
    }
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

/* Make the area that ends at `end` longer, if there is room. */
static bool grow_in_place(struct address_space *mm, virt_addr_t end, size_t more)
{
    struct vma *v = mm_find_vma(mm, end - 1), *next;

    if (v->end != end || more > USER_ADDRESS_MAX - end)
        return false;
    next = vma_next(mm, v);
    if (next && next->start - end < more)
        return false;
    v->end += more;
    vma_join_next(mm, v);
    return true;
}

long mm_remap(struct address_space *mm, virt_addr_t from, size_t old_len, size_t new_len,
              bool may_move, virt_addr_t to)
{
    struct list_head gone = LIST_HEAD_INIT(gone);
    struct vma *v, *moved;
    u64 flags;
    long rc = 0;

    if (!range_valid(from, from + old_len) || !new_len || new_len > USER_ADDRESS_MAX)
        return -EINVAL;
    if (to && (!range_valid(to, to + new_len) ||
               (to < from + old_len && from < to + new_len)))
        return -EINVAL;
    moved = kmalloc_zeroed(sizeof(*moved));
    if (!moved)
        return -ENOMEM;

    flags = spinlock_irqsave(&mm->lock);
    v = mm_find_vma(mm, from);
    if (!v || v->end < from + old_len)
        rc = -EFAULT;
    else if (new_len > old_len)
        rc = check_limits(mm, new_len - old_len, v->prot, v->flags, to, to ? to + new_len : 0);
    if (rc == 0 && new_len < old_len) {
        rc = range_clear(mm, from + new_len, from + old_len, &gone);
        old_len = new_len;
    }
    if (rc < 0)
        goto out;
    if (!to && (new_len == old_len ||
                grow_in_place(mm, from + old_len, new_len - old_len))) {
        rc = (long)from;
        goto out;
    }

    if (to)
        rc = range_clear(mm, to, to + new_len, &gone);
    else if (!may_move || !(to = find_free(mm, new_len)))
        rc = -ENOMEM;
    if (rc == 0)
        rc = vma_split_range(mm, from, from + old_len);
    if (rc == 0)
        rc = vmm_move_range(mm->pgd, from, to, old_len);
    if (rc < 0)
        goto out;
    *moved = *mm_find_vma(mm, from);
    if (moved->file)
        file_get(moved->file);
    range_clear(mm, from, from + old_len, &gone);
    moved->start = to;
    moved->end = to + new_len;
    vma_insert(mm, moved);
    moved = NULL;
    rc = (long)to;
out:
    spinlock_unlock_irqrestore(&mm->lock, flags);
    vma_free_list(&gone);
    vma_free(moved);
    return rc;
}
