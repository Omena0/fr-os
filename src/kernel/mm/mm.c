/*
 * mm.c — address spaces and the virtual memory areas inside them.
 *
 * A process address space is a PML4 plus a sorted list of VMAs. The VMAs
 * describe what the address space *means*; the page tables describe what is
 * currently *there*. The two are deliberately allowed to disagree: a VMA is a
 * promise that a range is the process's to use, and nothing in it is backed
 * until a fault asks for a specific page. That is what makes an 8 MiB user
 * stack with a 4 KiB footprint cost one page table, and it is why this file
 * owns the fault path rather than delegating it.
 *
 * Everything here is called from two very different places — a syscall making
 * a normal kernel call, and the #PF handler running with interrupts already
 * off — so no function may sleep, and every one that touches the list takes
 * the address space lock with spinlock_irqsave() rather than a bare acquire.
 *
 * The one structural deviation from the design in vmm.h: the VMA list is
 * searched linearly. vmm.h's comment describes a sorted array searched in
 * O(log n), but struct address_space carries a list_head and a count, not an
 * array, and a linked list has no random access for a binary search to use.
 * The search below early-exits on the first candidate rather than pretending
 * to be logarithmic. A process in this kernel has on the order of ten VMAs, so
 * the difference is not measurable; a process with ten thousand would want the
 * rbtree that the header's comment already describes but the struct does not
 * carry. See the note in the report.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <klog.h>
#include <panic.h>
#include <kstring.h>
#include <percpu.h>
#include <pmm.h>
#include <task.h>
#include <vmm.h>
#include <interrupt.h>
#include <drivers/serial.h>
#include <uapi/errno.h>

extern phys_addr_t kernel_pgd;

KLOG_SUBSYSTEM("mm");

/* ------------------------------------------------------ user layout -------- */

/*
 * The user half of the address space. MM_USER_LIMIT is the same boundary
 * process.c gates user pointers on, and the two must agree: a range that mm.c
 * will place a VMA in but process.c refuses to touch is a range where a process
 * can mmap memory it can never read.
 */
#define MM_USER_LIMIT   0x0000800000000000ULL

#define MM_STACK_TOP    0x00007FFFFFFFF000ULL
#define MM_STACK_SIZE   (8ULL << 20)
#define MM_STACK_BASE   (MM_STACK_TOP - MM_STACK_SIZE)

/*
 * The program break starts well above a typical ET_EXEC load address and well
 * below the mmap region, so a growing heap never walks into a mapping the
 * loader put there. elf.c moves both start_brk and brk up to the end of the
 * image once it knows where that is; this is only the floor for an address
 * space that has not been through a loader.
 */
#define MM_BRK_BASE     0x0000100000000000ULL

/*
 * mmap grows upward from here, which is also elf.c's seed when mmap_base is
 * still zero. It is far enough below the stack that a process cannot run out
 * of mmap space before the stack, and both share MM_MMAP_LIMIT.
 */
#define MM_MMAP_BASE    0x0000200000000000ULL
#define MM_MMAP_LIMIT   MM_STACK_BASE

/* ------------------------------------------------------------- vmas -------- */

/*
 * One VMA, zeroed and unlinked.
 *
 * vmalloc rather than kmalloc: a VMA is 64 bytes and lives for the life of the
 * process, so the allocation rate is a handful per mapping operation rather
 * than a hot path, and vmalloc's slab-free first-fit is the cheaper thing to
 * carry into every fault. The block comes back zeroed anyway, but vfree() only
 * releases the block for reuse and the next allocation may be the slab's
 * poisoned-memory path on some other allocator, so the memset is what actually
 * establishes the invariant.
 */
static struct vma *vma_alloc(void)
{
    struct vma *v = vmalloc(sizeof(*v));

    if (!v)
        return NULL;

    memset(v, 0, sizeof(*v));
    list_init(&v->list);
    return v;
}

static void vma_free(struct vma *v)
{
    if (v)
        vfree(v);
}

static void vma_copy(struct vma *dst, const struct vma *src)
{
    dst->start = src->start;
    dst->end = src->end;
    dst->prot = src->prot;
    dst->flags = src->flags;
    dst->phys_base = src->phys_base;
    dst->file = src->file;
    dst->file_offset = src->file_offset;
}

/*
 * Locate the insertion point for a VMA starting at `start`, and note whether it
 * would overlap an existing one.
 *
 * Insertion and the overlap test are the same walk: the VMA that would follow
 * the new one is the first candidate for an overlap, and everything before it
 * is strictly below. The caller uses the two results to insert and to reject,
 * so the list is walked once and the decision to insert and the decision to
 * reject can never be made from two different views of the list.
 *
 * `overlap` reports a VMA that intersects [start, end), in either direction.
 * A VMA that begins exactly at `end` is disjoint and is not reported, which
 * lets an adjacent mapping or split half be re-inserted without a false
 * positive. `before` is the node the caller must insert after.
 */
static void vma_insertion_point(struct address_space *mm, virt_addr_t start,
                virt_addr_t end, struct list_head **before,
                bool *overlap)
{
    struct list_head *pos;

    *before = NULL;
    *overlap = false;

    list_for_each(pos, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        /* Half-open: [v->start, v->end) starts at v->end at the earliest,
         * so a VMA beginning at `end` shares no page with the range and
         * neither it nor anything after it can overlap. Testing `>` here
         * instead of `>=` reported those as overlaps, which turned every
         * re-insert of a freed range into -EEXIST. */
        if (v->start >= end)
            break;
        /* Both halves matter. `v->start >= start` alone misses a VMA that
         * begins below the range and extends up into it -- the case where a
         * new mapping is dropped into the middle of an existing one, which
         * then overlaps it and lands out of order. */
        if (v->end > start)
            *overlap = true;
        *before = pos;
    }

    if (*before == NULL)
        *before = &mm->vma_list;
}

struct vma *mm_find_vma(struct address_space *mm, virt_addr_t addr)
{
    struct list_head *pos;

    if (!mm)
        return NULL;

    /*
     * The list is sorted by start and the VMAs do not overlap, so the first
     * entry that ends past `addr` is the only one that can contain it: every
     * later entry starts at or after that one's start, which is already past
     * `addr`. Returning on the first candidate rather than comparing the
     * whole list is what makes the stack, the heap and the most recent mmap
     * all cost a fraction of the walk.
     *
     * The caller holds mm->lock. Taking it here instead would deadlock the
     * fault path, which already holds the lock across the VMA lookup and
     * the mapping that has to happen before the VMA can be released.
     */
    list_for_each(pos, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        if (v->end <= addr)
            continue;
        if (v->start > addr)
            return NULL;
        return v;
    }

    return NULL;
}

/* ------------------------------------------------- address spaces ----------- */

/*
 * The PML4 entries every address space shares with the kernel's, and the only
 * three it has:
 *
 *   256  the direct map, 0x0000800000000000
 *   384  vmalloc,       0x0000c00000000000  (VMALLOC_AREA)
 *   511  the kernel window, 0x0000ff8000000000
 *
 * They are shared, not copied: both address spaces point at the same PDPT
 * pages, which is what makes creating an address space cheap. They must also
 * be shared for correctness, or the kernel loses part of itself the moment CR3
 * is switched -- see mm_create() for what that cost.
 *
 * One list, used by both the copy and the teardown. Two separate literals in
 * two separate functions is how the third one gets missed: 256 and 511 were
 * right for the direct map and the kernel window, and 384 was dropped, so every
 * vmalloc address went unmapped in every process.
 */
static const unsigned mm_shared_pml4[] = { 256, 384, 511 };

static bool pml4_is_shared(unsigned i)
{
    for (unsigned n = 0; n < sizeof(mm_shared_pml4) / sizeof(*mm_shared_pml4); n++)
        if (mm_shared_pml4[n] == i)
            return true;
    return false;
}

struct address_space *mm_create(void)
{
    phys_addr_t pgd;
    struct address_space *mm;
    uint64_t *src, *dst;

    mm = vmalloc(sizeof(*mm));
    if (!mm)
        return NULL;

    pgd = pt_alloc_zeroed(1);
    if (!pgd) {
        vfree(mm);
        return NULL;
    }

    /*
     * Three entries and nothing else: the direct map, vmalloc, and the
     * kernel's negative canonical half. Everything between them is the user
     * half, and a new address space must start with none of it mapped -- an
     * address space that inherited the parent's user mappings would make
     * every VMA a description of something that may or may not still be
     * there.
     *
     * 384 was missing, and missing it costs the kernel its own memory. Every
     * task struct, every kernel stack and every kmalloc() over 4096 lives
     * at VMALLOC_AREA, which is PML4 index 384. An address space without it
     * is fine right up until CR3 is switched, and then the first thing the
     * scheduler does -- compare prev->mm with next->mm, or push a return
     * address on a task's kernel stack -- lands on an unmapped page and
     * faults. Measured by walking the live table: the kernel PGD has exactly
     * three populated PML4 entries, 256/384/511, and the process PGD had two.
     *
     * Note what that failure looks like: the fault address is a perfectly
     * ordinary kernel stack, the page tables are valid, and nothing about
     * the page that faulted is unusual. The missing entry is in a fourth-level
     * table belonging to a different PGD than the one being walked.
     *
     * The entries are shared, not copied; see mm_shared_pml4 above, which is
     * also why the teardown must leave them alone.
     *
     * The source is the kernel's own PML4 (vmm.c's kernel_pgd), not CR3.
     * mm_create() is called from sys_fork, where the CPU is running on the
     * parent's PML4 -- a process PML4, and a process PML4 is a snapshot of
     * the kernel's shared entries taken when that process was created.
     * vmalloc_grow() adds new VMALLOC_AREA mappings to the kernel PML4 after
     * the process already has its copy, so a snapshot is stale: the new
     * address space would inherit whatever vmalloc mappings happened to exist
     * at its parent's creation time, and any later kernel allocation would be
     * invisible to it. The canonical kernel_pgd is always current.
     *
     * Before copying, make sure every shared entry exists in kernel_pgd.
     * vmalloc (384) is built on first use; if no vmalloc has happened yet,
     * the entry is zero and the process would inherit nothing. Creating the
     * PDPT here is cheap (one page) and means the process always shares a
     * live chain -- later vmalloc_grow() calls add PD/PT entries under it
     * that the process sees because the PDPT itself is shared.
     */
    src = (uint64_t *)phys_to_virt(kernel_pgd);
    for (unsigned n = 0; n < sizeof(mm_shared_pml4) / sizeof(*mm_shared_pml4); n++) {
        unsigned idx = mm_shared_pml4[n];

        if (!(src[idx] & PTE_PRESENT)) {
            phys_addr_t pdpt = pt_alloc_zeroed(1);

            if (!pdpt)
                goto fail;
            src[idx] = pdpt | PTE_PRESENT | PTE_WRITE;
        }
    }
    dst = (uint64_t *)phys_to_virt(pgd);
    for (unsigned n = 0; n < sizeof(mm_shared_pml4) / sizeof(*mm_shared_pml4); n++)
        dst[mm_shared_pml4[n]] = src[mm_shared_pml4[n]];

    /*
     * Copy the PDPT contents from kernel_pgd so the process inherits the
     * kernel's page table mappings (direct map, vmalloc, kernel window).
     * The new pgd's PML4 entries now point to a freshly allocated PDPT page,
     * but that page is zeroed; we must copy the entries from kernel_pgd so
     * the address space is immediately functional.
     */
    for (unsigned n = 0; n < sizeof(mm_shared_pml4) / sizeof(*mm_shared_pml4); n++) {
        unsigned idx = mm_shared_pml4[n];
        if (src[idx] & PTE_PRESENT) {
            phys_addr_t src_pdpt = src[idx] & PTE_ADDR_MASK;
            phys_addr_t dst_pdpt = dst[idx] & PTE_ADDR_MASK;
            memcpy(phys_to_virt(dst_pdpt), phys_to_virt(src_pdpt), PAGE_SIZE);
        }
    }

    klog(KLOG_DEBUG, "mm_create: mm=%p pgd=%#lx kernel_pgd=%#lx dst[256]=%#lx dst[384]=%#lx dst[511]=%#lx\n",
         mm, (unsigned long)pgd, (unsigned long)kernel_pgd,
         (unsigned long)dst[256], (unsigned long)dst[384],
         (unsigned long)dst[511]);

    klog(KLOG_DEBUG, "mm: walk kernel_pgd mm@%p\n", mm);
    vmm_debug_walk(kernel_pgd, (virt_addr_t)(uintptr_t)mm);
    klog(KLOG_DEBUG, "mm: walk cr3 mm@%p\n", mm);
    vmm_debug_walk(read_cr3() & ~0xFFFULL, (virt_addr_t)(uintptr_t)mm);

    memset(mm, 0, sizeof(*mm));
    mm->pgd = pgd;
    spinlock_init(&mm->lock);
    spinlock_init(&mm->brk_lock);
    list_init(&mm->vma_list);
    mm->vma_count = 0;

    mm->start_brk = MM_BRK_BASE;
    mm->brk = MM_BRK_BASE;
    mm->stack_top = MM_STACK_TOP;
    mm->mmap_base = MM_MMAP_BASE;
    mm->mmap_next = MM_MMAP_BASE;
    mm->refcount = 1;

    klog(KLOG_DEBUG, "mm: address space pgd %#lx (kernel pgd %#lx)\n",
         (unsigned long)pgd, (unsigned long)kernel_pgd);
    return mm;

fail:
    /* Clean up on pt_alloc_zeroed failure for a shared PDPT. The pgd page
     * is freshly allocated and unmapped, mm is vmalloc'd but still empty. */
    pt_free(pgd, 1);
    klog(KLOG_ERROR, "mm_create: failed to allocate shared PDPT\n");
    return NULL;
}

void mm_get(struct address_space *mm)
{
    if (!mm)
        return;
    /* Relaxed: the new reference protects nothing the previous holder has
     * not already published, and the only ordering that matters is the
     * release side, which is in mm_put(). */
    __atomic_add_fetch(&mm->refcount, 1, __ATOMIC_RELAXED);
}

/* ------------------------------------------------- page table teardown ------ */

/*
 * Free one page table and everything below it.
 *
 * `level` is the architectural level: 3 a PDPT, 2 a PD, 1 a PT. Leaf frames
 * go back to pmm on the way out, because leaving them would turn every process
 * exit into a slow leak of exactly the memory the process was using.
 *
 * A PS entry below level 1 is a large leaf — 2 MiB, or 1 GiB at the PDPT level
 * — and the frames behind it cannot be handed back individually without
 * splitting the mapping first. Nothing in the user path creates one: vmm.c's
 * vmm_map_page() always builds 4 KiB leaves, and the only 2 MiB and 1 GiB
 * mappings in the system are the direct map, which is never reached from here
 * because the caller skips the two PML4 entries shared with the kernel. The
 * case is therefore a leak on a path that does not exist yet, and a leak is
 * the right answer to a path that does not exist yet.
 */
static void free_page_table(phys_addr_t table, unsigned level)
{
    uint64_t *entries = (uint64_t *)phys_to_virt(table);

    for (unsigned i = 0; i < 512; i++) {
        uint64_t e = entries[i];

        if (!(e & (PTE_PRESENT | PTE_PROTNONE)))
            continue;
        if (level == 1) {
            pmm_free_pages(phys_to_page(e & PTE_ADDR_MASK), 0);
        } else if (e & PTE_PS) {
            continue;
        } else {
            free_page_table(e & PTE_ADDR_MASK, level - 1);
        }
    }

    pmm_free_pages(phys_to_page(table), 0);
}

/*
 * Tear down every page table this address space owns.
 *
 * Indices 256 and 511 are skipped because those PDPT pages were shared with
 * the kernel's PML4 by mm_create(). Freeing them would free the direct map,
 * vmalloc or the kernel window out from under every other address space and
 * under the kernel itself. The other 510 entries were reached only through
 * this PML4, so anything below them is provably this address space's own.
 */
static void mm_free_page_tables(phys_addr_t pgd)
{
    uint64_t *entries = (uint64_t *)phys_to_virt(pgd);

    klog(KLOG_DEBUG, "mm: freeing page tables pgd=%#lx pml4[256]=%#lx pml4[384]=%#lx pml4[511]=%#lx\n",
         (unsigned long)pgd, (unsigned long)entries[256],
         (unsigned long)entries[384], (unsigned long)entries[511]);

    for (unsigned i = 0; i < 512; i++) {
        uint64_t e = entries[i];

        /* A shared PDPT belongs to the kernel PGD as well. Freeing it here
         * would unmap the direct map, vmalloc or the kernel window out from
         * under every other address space, including the one freeing this
         * one. */
        if (pml4_is_shared(i))
            continue;
        if (!(e & PTE_PRESENT) || (e & PTE_PS))
            continue;

        free_page_table(e & PTE_ADDR_MASK, 3);
        entries[i] = 0;
    }

    pmm_free_pages(phys_to_page(pgd), 0);
}

void mm_put(struct address_space *mm)
{
    phys_addr_t pgd;
    u64 flags;

    if (!mm)
        return;

    /* Acq_rel pairs with mm_get()'s relaxed increment: the releasing CPU's
     * writes have to be visible to whichever CPU observes the count reach
     * zero, or that CPU frees a VMA another CPU is still walking. */
    if (__atomic_sub_fetch(&mm->refcount, 1, __ATOMIC_ACQ_REL) != 0)
        return;

    flags = spinlock_irqsave(&mm->lock);

    /* The page tables go before the VMAs, because freeing a table already
     * returns every frame the VMAs' pages occupied. Walking the VMAs
     * afterwards to unmap them would find nothing. */
    pgd = mm->pgd;
    mm->pgd = 0;
    mm_free_page_tables(pgd);

    struct list_head *pos, *tmp;

    list_for_each_safe(pos, tmp, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        list_del(&v->list);
        vma_free(v);
    }
    mm->vma_count = 0;

    spinlock_unlock_irqrestore(&mm->lock, flags);

    vfree(mm);
}

/* --------------------------------------------------------- vm manip --------- */

/*
 * Drop [start, end) from the VMA list, splitting a straddling VMA in two.
 *
 * The caller holds mm->lock. Returns -ENOMEM having changed nothing if the
 * split cannot be allocated, so every failure path leaves the list exactly as
 * it was.
 */
static int vma_punch(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    struct vma *head = NULL;
    struct vma *tail = NULL;
    struct list_head *pos, *tmp;
    int rc = 0;

    /*
     * Two VMAs can need attention, and they can be the same one: the VMA
     * containing `start` keeps everything below it, and the VMA containing
     * `end` keeps everything above it. On a sorted, non-overlapping list at
     * most one contains each, so one pass finds both.
     *
     * The tail is allocated here, before anything is modified, which is what
     * makes the removal itself infallible: a caller that gets -ENOMEM here
     * gets an untouched address space rather than one missing a VMA it was
     * told still exists.
     *
     * The tail's existence is keyed on `v->end > end`, not "head straddles":
     * a VMA that contains `start` but ends before `end` contributes no tail,
     * because everything from its end to `end` is being removed anyway. The
     * VMA containing `end` is a separate entry that the second pass trims in
     * place.
     */
    list_for_each(pos, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        if (v->end <= start)
            continue;
        if (v->start >= end)
            break;
        if (v->start < start) {
            head = v;
            if (v->end > end) {
                tail = vma_alloc();
                if (!tail) {
                    rc = -ENOMEM;
                    goto out;
                }
                vma_copy(tail, v);
                tail->start = end;
            }
            continue;
        }
        /* Not the head, so there is nothing to pre-allocate: whatever this
         * is, the second pass either deletes it whole or moves its start. */
        break;
    }

    list_for_each_safe(pos, tmp, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        if (v->end <= start)
            continue;
        if (v->start >= end)
            break;

        if (v->start >= start && v->end <= end) {
            list_del(&v->list);
            mm->vma_count--;
            vma_free(v);
            continue;
        }

        /* The head. Its end moves up to `start`, and the piece that
         * survives past `end` is re-inserted after it so the list stays
         * sorted in the middle.
         *
         * `continue`, not `break`: the VMA containing `end` is a later
         * entry when the gap between the two VMAs is smaller than the
         * range, which is the common case for an mmap region. Breaking
         * here left that entry whole and moved this one's *start* to
         * `end`, producing an interval with end <= start and unmapping
         * nothing. */
        if (v == head) {
            v->end = start;
            if (tail) {
                list_add(&tail->list, &v->list);
                mm->vma_count++;
                tail = NULL;
            }
            continue;
        }

        /* The tail, when the removal stops inside a VMA. */
        v->start = end;
        break;
    }

    /*
     * A range that was never mapped is not an error: POSIX has munmap()
     * succeed on an address range it holds no mapping for, and syscall.c
     * returns this value directly to userspace.
     */
out:
    if (tail)
        vma_free(tail);
    return rc;
}

int mm_add_vma(struct address_space *mm, virt_addr_t start, virt_addr_t end,
           uint32_t prot, uint32_t flags)
{
    struct vma *v;
    struct list_head *before;
    bool overlap;
    int rc = 0;

    if (!mm)
        return -EINVAL;
    /* An empty range is not a VMA. Accepting one would put an entry into a
     * sorted list that no lookup can ever match and that every gap scan has
     * to step over. */
    if (end <= start)
        return -EINVAL;
    /* Unaligned bounds are a caller bug rather than something to round: the
     * caller's idea of where its mapping ends would silently differ from the
     * VMA's, and the next fault on the tail page would find no VMA for an
     * address the caller believes it owns. */
    if (!IS_ALIGNED(start, PAGE_SIZE) || !IS_ALIGNED(end, PAGE_SIZE))
        return -EINVAL;
    /* Same reasoning for the user half: a VMA above the limit describes
     * kernel addresses, which are mapped by the shared PML4 entries and are
     * not this file's to hand out. */
    if (start >= MM_USER_LIMIT || end > MM_USER_LIMIT)
        return -EINVAL;

    /* Allocated before the lock so the critical section stays a list walk.
     * vfree() on the error path takes vmalloc's own lock, which is a leaf, so
     * doing it outside is strictly better and not merely tidier. */
    v = vma_alloc();
    if (!v)
        return -ENOMEM;

    u64 irqflags = spinlock_irqsave(&mm->lock);

    vma_insertion_point(mm, start, end, &before, &overlap);

    if (overlap && !(flags & VM_FIXED)) {
        rc = -EEXIST;
        goto out;
    }

    if (overlap) {
        /*
         * VM_FIXED: the new mapping replaces whatever is there, exactly as
         * MAP_FIXED replaces rather than merges. Punching the range first
         * is what keeps the list a set of non-overlapping intervals —
         * unlinking only the last overlapping VMA would leave the new entry
         * overlapping the ones before it, and every gap scan and every
         * lookup would then be walking a list it cannot reason about.
         *
         * The overlap may need a VMA to be split, which is why this can
         * fail at all; on failure nothing has been changed.
         */
        rc = vma_punch(mm, start, end);
        if (rc < 0)
            goto out;
        vma_insertion_point(mm, start, end, &before, &overlap);
    }

    v->start = start;
    v->end = end;
    v->prot = prot;
    v->flags = flags;
    /*
     * list_add(), not list_add_tail(). vma_insertion_point() returns the
     * node the new VMA belongs *after* -- the last one that starts below
     * `end` -- and list_add() is "insert immediately after pos".
     * list_add_tail() splices in at pos->prev, so it put every VMA but the
     * first one position too early, and the first insertion into a
     * non-empty list landed at the head: the list came out reversed, and
     * mm_find_vma() then returned NULL for an address the process owns,
     * because it early-returns on the first entry that starts above addr.
     * On the empty list both forms agree, which is why one VMA looked fine.
     */
    list_add(&v->list, before);
    mm->vma_count++;

out:
    spinlock_unlock_irqrestore(&mm->lock, irqflags);
    if (rc < 0)
        vma_free(v);
    return rc;
}

int mm_remove_vma(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    u64 flags;
    int rc;

    if (!mm)
        return -EINVAL;
    if (end <= start)
        return -EINVAL;
    if (!IS_ALIGNED(start, PAGE_SIZE) || !IS_ALIGNED(end, PAGE_SIZE))
        return -EINVAL;
    /* The same user-half bound mm_add_vma() applies. syscall.c's
     * mmap(MAP_FIXED) punches the range and *then* adds, discarding this
     * function's return value, so a request above the limit used to destroy
     * the process's own mappings there and fail the add afterwards. Symmetry
     * with the insert is what makes the pair refuse instead. */
    if (start >= MM_USER_LIMIT || end > MM_USER_LIMIT)
        return -EINVAL;

    flags = spinlock_irqsave(&mm->lock);
    rc = vma_punch(mm, start, end);
    if (rc == 0)
        rc = vmm_unmap_range(mm->pgd, start, end);
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

/*
 * Discard resident anonymous pages without removing their VMAs. Subsequent
 * accesses fault them back as zero-filled pages. The VMA lock serializes this
 * with page faults, mprotect and munmap.
 */
int mm_discard_pages(struct address_space *mm, virt_addr_t start,
                     virt_addr_t end)
{
    struct vma *v;
    u64 flags;
    int rc;

    if (!mm || end <= start ||
        !IS_ALIGNED(start, PAGE_SIZE) || !IS_ALIGNED(end, PAGE_SIZE) ||
        start >= MM_USER_LIMIT || end > MM_USER_LIMIT)
        return -EINVAL;

    flags = spinlock_irqsave(&mm->lock);
    v = mm_find_vma(mm, start);
    if (!v || start < v->start || end > v->end || !(v->flags & VM_ANON)) {
        spinlock_unlock_irqrestore(&mm->lock, flags);
        return -EINVAL;
    }

    rc = vmm_unmap_range(mm->pgd, start, end);
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

/*
 * Change a protection range contained in one VMA. Metadata splits and resident
 * PTE updates occur under the same address-space lock so another thread cannot
 * fault a page using the old permissions between those operations.
 */
int mm_protect_vma(struct address_space *mm, virt_addr_t start,
                   virt_addr_t end, uint32_t prot)
{
    struct vma *v, *middle = NULL, *tail = NULL;
    u64 flags;

    if (!mm || end <= start ||
        !IS_ALIGNED(start, PAGE_SIZE) || !IS_ALIGNED(end, PAGE_SIZE) ||
        start >= MM_USER_LIMIT || end > MM_USER_LIMIT)
        return -EINVAL;

    flags = spinlock_irqsave(&mm->lock);
    v = mm_find_vma(mm, start);
    if (!v || start < v->start || end > v->end) {
        spinlock_unlock_irqrestore(&mm->lock, flags);
        return -EINVAL;
    }

    if (start > v->start) {
        middle = vma_alloc();
        if (!middle)
            goto nomem;
        vma_copy(middle, v);
    }
    if (end < v->end) {
        tail = vma_alloc();
        if (!tail)
            goto nomem;
        vma_copy(tail, v);
    }

    for (virt_addr_t addr = start; addr < end; addr += PAGE_SIZE)
        vmm_protect_page(mm->pgd, addr, prot);

    if (middle) {
        middle->start = start;
        middle->end = end;
        middle->prot = prot;
        v->end = start;
        list_add(&middle->list, &v->list);
        mm->vma_count++;
        if (tail) {
            tail->start = end;
            list_add(&tail->list, &middle->list);
            mm->vma_count++;
            tail = NULL;
        }
        middle = NULL;
    } else if (tail) {
        tail->start = end;
        v->end = end;
        v->prot = prot;
        list_add(&tail->list, &v->list);
        mm->vma_count++;
        tail = NULL;
    } else {
        v->prot = prot;
    }

    spinlock_unlock_irqrestore(&mm->lock, flags);
    return 0;

nomem:
    if (middle)
        vma_free(middle);
    if (tail)
        vma_free(tail);
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return -ENOMEM;
}

virt_addr_t mm_find_free(struct address_space *mm, size_t len, size_t align)
{
    struct list_head *pos;
    virt_addr_t cand, limit;

    if (!mm || !len)
        return 0;

    if (align < PAGE_SIZE)
        align = PAGE_SIZE;
    /* An alignment that is not a power of two cannot be satisfied by the
     * mask arithmetic below, and asking for one is a caller bug rather than
     * something to round to the nearest power of two. */
    if (align & (align - 1))
        return 0;

    len = ALIGN_UP(len, PAGE_SIZE);
    if (len > MM_MMAP_LIMIT)
        return 0;

    u64 flags = spinlock_irqsave(&mm->lock);

    /* Start above everything handed out so far rather than at mmap_base:
     * re-scanning the low holes on every call is what turns a fragmented
     * address space into an O(n^2) mmap loop. */
    virt_addr_t start = mm->mmap_next > mm->mmap_base ? mm->mmap_next
                              : mm->mmap_base;

    cand = ALIGN_UP(start, align);
    limit = MM_MMAP_LIMIT - len;

    list_for_each(pos, &mm->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        if (v->end <= cand)
            continue;
        if (v->start >= cand + len)
            break;          /* the whole run fits below this VMA */
        cand = ALIGN_UP(v->end, align);
    }

    if (cand <= limit) {
        virt_addr_t got = cand;

        mm->mmap_next = cand + len;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        return got;
    }

    spinlock_unlock_irqrestore(&mm->lock, flags);
    klog(KLOG_DEBUG, "mm: no free range of %#zx bytes below %#lx\n",
         (size_t)len, (unsigned long)MM_MMAP_LIMIT);
    return 0;
}

/* ------------------------------------------------------- page faults -------- */

/*
 * The address space the CPU is actually running in.
 *
 * A #PF carries the faulting address and nothing else: no pointer to the mm it
 * belongs to. The running task is the only thing that connects the two, and it
 * is the right answer because CR3 belongs to the running task too — the kernel
 * executes on the process's own PML4 in this design, so a CR3 that disagrees
 * with t->mm means the fault is not this task's business at all.
 */
struct address_space *current_mm(void)
{
    struct task *t = current_task();

    if (!t || !t->mm)
        return NULL;
    if ((read_cr3() & ~0xFFFULL) != t->mm->pgd)
        return NULL;
    return t->mm;
}

/*
 * Does this VMA permit the access the CPU reported?
 *
 * The CPU will fault again on the same instruction if the page is mapped with
 * more permission than the VMA grants, so a mapping that ignores this is a way
 * to turn a PROT_READ page into a writable one the first time it faults in.
 * Granting the VMA's protection rather than the fault's is what makes the
 * check below and the mapping above agree.
 */
static bool vma_allows(const struct vma *vma, uint64_t error_code)
{
    /* A PROT_NONE VMA must not turn its deliberate non-present PTE into a
     * demand-zero allocation on the next access. */
    if (!(vma->prot & (VM_READ | VM_WRITE | VM_EXEC)))
        return false;
    if ((error_code & PF_WRITE) && !(vma->prot & VM_WRITE))
        return false;
    if ((error_code & PF_FETCH) && !(vma->prot & VM_EXEC))
        return false;
    if ((error_code & PF_USER) && !(vma->prot & VM_USER))
        return false;
    return true;
}

/*
 * Print a 64-bit value in hex directly to the serial port, bypassing the
 * klog writer, which corrupts its output with NUL runs under QEMU.
 */
static void serial_puthex(u64 v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[18];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    for (i = 17; i >= 2; i--) {
        buf[i] = hex[v & 0xf];
        v >>= 4;
    }
    serial_puts(buf);
}

long vmm_handle_page_fault(struct address_space *mm, virt_addr_t addr,
                uint64_t error_code)
{
    struct vma *vma;
    struct page *page;
    virt_addr_t virt;
    u64 flags;
    long rc = -EFAULT;

    virt = addr & PAGE_MASK;

    /* The kernel half is described by the shared PML4 entries, never by a
     * VMA. If the fault is on a kernel address, check the canonical
     * kernel_pgd for a mapping. If present there, the shared page tables
     * should already be visible - flush TLB and retry. */
    if (virt >= MM_USER_LIMIT) {
        phys_addr_t have = 0;
        if (vmm_lookup_page(kernel_pgd, virt, &have, NULL)) {
            /* Mapping exists in kernel_pgd; the shared PML4 entries
             * should make it visible. Flush TLB for current CR3 and retry. */
            vmm_tlb_flush_entry(kernel_pgd, virt);
            return 0;
        }

        serial_puts("PF: kernel addr not present in kernel_pgd; ");
        serial_puts("walk current CR3:\n");

        /* Walk current CR3's page tables to find where it breaks. */
        {
            phys_addr_t cur = read_cr3() & ~0xFFFULL;
            uint64_t *pml4 = (uint64_t *)phys_to_virt(cur);
            unsigned pml4_idx = PML4_ENTRY_OF(virt);
            uint64_t pml4e = pml4[pml4_idx];
            serial_puts("  pml4e=");
            serial_puthex(pml4e);
            serial_puts("\n");
            if (pml4e & PTE_PRESENT) {
                uint64_t *pdpt = (uint64_t *)phys_to_virt(pml4e & PTE_ADDR_MASK);
                unsigned pdpt_idx = PDPT_ENTRY_OF(virt);
                uint64_t pdpte = pdpt[pdpt_idx];
                serial_puts("  pdpte=");
                serial_puthex(pdpte);
                serial_puts("\n");
                if (pdpte & PTE_PRESENT) {
                    uint64_t *pd = (uint64_t *)phys_to_virt(pdpte & PTE_ADDR_MASK);
                    unsigned pd_idx = PD_ENTRY_OF(virt);
                    uint64_t pde = pd[pd_idx];
                    serial_puts("  pde=");
                    serial_puthex(pde);
                    serial_puts("\n");
                    if (!(pde & PTE_PS)) {
                        uint64_t *pt = (uint64_t *)phys_to_virt(pde & PTE_ADDR_MASK);
                        unsigned pt_idx = PT_ENTRY_OF(virt);
                        uint64_t pte = pt[pt_idx];
                        serial_puts("  pte=");
                        serial_puthex(pte);
                        serial_puts("\n");
                    } else {
                        serial_puts("  large page\n");
                    }
                }
            }
        }

        return -EFAULT;
    }

    if (!mm)
        return -EFAULT;

    /*
     * The demand decision belongs to the VMA, not to bit 0 of the error
     * code.
     *
     * This used to read `if (!(error_code & PF_PRESENT)) return -EACCES;`
     * first, on the reasoning that bit 0 clear means "the page is present and
     * the access was refused". That is the SDM's meaning of the bit, and the
     * check is right for a *kernel* fault, where a refused access really is a
     * bug in the kernel.
     *
     * It is the wrong gate for a *user* fault, for two reasons.
     *
     * First, the VMA is the authority. Linux's handle_mm_fault() does not
     * consult the P bit either: it looks the address up, and the vma's
     * vm_flags decide whether the access is legitimate. "The page is present"
     * and "this process may write here" are different questions, and only the
     * second one belongs in a permission decision.
     *
     * Second, and concretely: the .bss tail of init's last PT_LOAD is
     * deliberately left unmapped -- elf.c says so, and the fault path is
     * supposed to fill it -- and the page genuinely is not present in the
     * tables. Yet the CPU reported error code 0x6, bit 0 *clear*. Measured
     * live, same boot: the PTE for the faulting page read zero, while both
     * QEMU's -d int and the kernel's own frame said 0x6. Whichever way that
     * discrepancy is explained, gating on the bit means a page that is
     * provably absent gets refused for being "present", and userspace never
     * starts. A VMA lookup plus a prot check answers the question the caller
     * actually has, and is correct whichever way the bit reads.
     *
     * The kernel-side refusal is kept, below, for faults at or above
     * MM_USER_LIMIT and for reserved-bit violations.
     */
    if (error_code & PF_RESERVED)
        return -EFAULT;

    /* Held across the whole fault, not just the lookup: the page allocated
     * below has to be mapped while the address space cannot be torn down, and
     * the VMA cannot be released while its page is being installed. */
    flags = spinlock_irqsave(&mm->lock);

    vma = mm_find_vma(mm, virt);
    if (!vma) {
        klog(KLOG_DEBUG, "mm: fault %#lx, no VMA (err %#lx)\n",
             (unsigned long)virt, (unsigned long)error_code);
        goto out;
    }

    /*
     * File-backed mappings are not implementable yet. There is no page
     * cache, no read path from a struct file, and no offset convention
     * between a VMA's file_offset and anything on disk, so mapping a
     * zero-filled page here would hand the process a file it never read:
     * correct enough to pass a test that only checks the address is mapped,
     * wrong in every way that matters. The caller turns this into SIGSEGV,
     * which is the correct outcome for a mapping the kernel cannot honour.
     */
    if (vma->file) {
        klog(KLOG_DEBUG, "mm: fault %#lx, file-backed VMA unsupported\n",
             (unsigned long)virt);
        goto out;
    }

    if (!vma_allows(vma, error_code)) {
        klog(KLOG_DEBUG,
             "mm: fault %#lx denied by VMA prot %#x (err %#lx)\n",
             (unsigned long)virt, vma->prot, (unsigned long)error_code);
        rc = -EACCES;
        goto out;
    }

    /* Another CPU faulting the same address, or a caller that pre-faulted
     * through user_memory_write(), left the page present already. Handing
     * back the frame here rather than mapping it is what stops the retry
     * from turning into an allocation leak. */
    {
        /* Presence, not "non-zero physical address" -- see vmm_lookup_page(). */
        phys_addr_t have = 0;

        if (vmm_lookup_page(mm->pgd, virt, &have, NULL)) {
            rc = 0;
            goto out;
        }
    }

    /* Zeroed because an anonymous page must read as zero, and pmm's PG_ZEROED
     * is a hint the caller cannot see: a page recycled from a previous
     * process, or from a page freed with contents still in it, is not zero.
     * The 4 KiB of stores per fault is cheaper than a process observing
     * another process's memory. */
    page = pmm_alloc_page(0);
    if (!page) {
        rc = -ENOMEM;
        goto out;
    }
    memset(phys_to_virt(page_to_phys(page)), 0, PAGE_SIZE);

    if (vmm_map_page(mm->pgd, virt, page_to_phys(page), vma->prot | VM_USER)) {
        pmm_free_pages(page, 0);
        rc = -ENOMEM;
        goto out;
    }

    rc = 0;

out:
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}
