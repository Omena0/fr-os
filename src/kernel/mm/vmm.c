/*
 * vmm.c — page tables, the direct map, and the CR3 switch.
 *
 * The hard part is not any individual function; it is that the first function
 * cannot use anything the later ones provide. Building a page table means
 * writing to memory addressed by a page table that does not exist yet, and the
 * direct map is itself one of the things being built here. The bootstrap gets
 * out of that with a static pool inside the kernel image, which works because
 * the bootloader is still identity-mapping that image when vmm_init() runs.
 *
 * Boot order: vmm_init(), vmm_switch_to_kernel_pgd(), pmm_init(). pmm_init()
 * cannot come first because it places its bitmaps through phys_to_virt(), and
 * that does not resolve until the direct map exists.
 */
#include <vmm.h>

#include <console.h>
#include <cpu_features.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <panic.h>
#include <percpu.h>
#include <types.h>

KLOG_SUBSYSTEM("vmm");

/* Provided by the link script. */
extern char __kernel_stack_top[];

/* The PML4 the kernel runs on. Per-CPU CR3 values are only needed once processes
 * exist, and those PML4s are built from copies of this one. */
phys_addr_t kernel_pgd;

/*
 * The least that the direct map covers. Device registers and firmware tables are below
 * 4 GiB, and mapping that much costs the same whether there is memory or not.
 */
#define DIRECT_MAP_MIN (4ULL << 30)

/* The most, with pages of 1 GiB: what one PDPT covers. */
#define DIRECT_MAP_MAX (512ULL << 30)

static phys_addr_t direct_map_bytes;

phys_addr_t vmm_direct_map_end(void)
{
    return direct_map_bytes;
}

/*
 * How much of the kernel window is mapped up front: eight page tables of 512
 * entries, so 16 MiB. The loaded image ends at _ebss, which is 0x1C8000, and
 * __kernel_stack_top is that same address, so this is over 8x the headroom the
 * current link needs.
 */
#define KERNEL_WINDOW_PTS 8

/* ------------------------------------------------- early access ------------ */

/*
 * Physical memory, addressed directly.
 *
 * The bootloader's tables identity-map the low 4 GiB, so a physical address is
 * also a usable virtual address until the CR3 is replaced. This is the only
 * code in the kernel that may rely on that, which is why it is a function and
 * not a comment: after the switch the same expression silently means something
 * different, and anyone reading it later needs to be able to find every place
 * that depends on which regime it is in.
 */
static inline void *early_phys(phys_addr_t phys)
{
    return (void *)(uintptr_t)phys;
}

/*
 * The physical address of anything linked into the kernel is
 * kernel_virt_to_phys() of its link address, which is vmm.h's
 * KERNEL_LANDING_ADDR-offset translation and not an identity map of low
 * memory. This file deliberately keeps no second copy of that rule: the two
 * facts about the window -- which PDPT entry it is reached through and what
 * physical address it is an alias of -- live with KERNEL_VIRT_BASE in boot.h,
 * which the bootloader includes too, and are the only two that have to agree
 * between the loader's tables and these.
 */

/* ------------------------------------------------- bootstrap pool ---------- */

/*
 * The first PML4 and its tables, carved from the kernel image rather than from
 * the allocator, because there is no allocator yet.
 *
 * These pages are physically inside the image: boot_pt_pool is at link offset
 * 0x1AF000, so the pool is physical 0x2AF000-0x2BF000, well above the low
 * megabyte that main.c reserves. They stay reserved for the life of the kernel:
 * a page table that something might still be walking is not worth reclaiming,
 * and there are only a few dozen of them. Nothing in this file can make that
 * true -- it is a property of what pmm is told to reserve, not of these tables
 * -- so the claim is recorded here as something the rest of the kernel has to
 * honour rather than something achieved here.
 */
#define BOOT_PT_POOL_PAGES 16
static uint8_t boot_pt_pool[BOOT_PT_POOL_PAGES * PAGE_SIZE]
    __attribute__((aligned(PAGE_SIZE)));

static phys_addr_t pool_next;

/* Set once the CR3 write in vmm_switch_to_kernel_pgd() has happened. */
static bool direct_map_live;

void *vmm_boot_ptr(phys_addr_t phys)
{
    return direct_map_live ? phys_to_virt(phys) : early_phys(phys);
}

/*
 * One zeroed page from the pool.
 *
 * The zeroing is not tidiness. An entry of all zeros reads as "not present",
 * which is exactly what an unbuilt table has to look like; a table carrying
 * stale bits from a previous boot would alias whatever they happened to point
 * at. The first tables the kernel builds are the ones every later fault walks
 * through, so this is the single place where that assumption is established.
 */
static phys_addr_t boot_table_alloc(void)
{
    phys_addr_t phys;

    if (pool_next >= BOOT_PT_POOL_PAGES)
        panic("vmm: bootstrap page table pool exhausted");

    phys = kernel_virt_to_phys((virt_addr_t)(uintptr_t)boot_pt_pool) +
           pool_next * PAGE_SIZE;
    pool_next++;

    memset(early_phys(phys), 0, PAGE_SIZE);
    return phys;
}

/* ------------------------------------------------- TLB helpers ------------- */

static void tlb_flush_entry(phys_addr_t pgd, virt_addr_t virt)
{
    phys_addr_t cur_cr3 = read_cr3() & ~0xFFFULL;
    if (cur_cr3 == pgd) {
        invlpg(virt);
        return;
    }
    /* Check if the current CR3 shares the top-level entry (PML4) with the
       target pgd for this virtual address. Shared PML4 indices are:
       256 (direct map), 384 (vmalloc), 511 (kernel window). */
    unsigned idx = PML4_ENTRY_OF(virt);
    uint64_t *cur_pml4 = phys_to_virt(cur_cr3);
    uint64_t *target_pml4 = phys_to_virt(pgd);
    if (cur_pml4[idx] == target_pml4[idx]) {
        invlpg(virt);
    }
}

/* Public wrapper for callers outside vmm.c (the page-fault handler). */
void vmm_tlb_flush_entry(phys_addr_t pgd, virt_addr_t virt)
{
    tlb_flush_entry(pgd, virt);
}

/* ------------------------------------------------- table walking ----------- */

/*
 * Return the physical address of the table at `level` for `virt`, where level 4
 * is the PML4, 3 a PDPT, 2 a PD, and 1 a PT.
 *
 * Returns 0 when the walk stops early, which is the ordinary answer for an
 * unmapped address and not something the caller has to tell apart from a fault.
 *
 * The walk never descends into a leaf: below a PD entry with PS set there is no
 * table, only the rest of the address, so descending would read a physical
 * address as a pointer. The leaf PTE, when there is one, is returned through
 * `leaf` and is always indexed by PT_ENTRY_OF regardless of the level asked
 * for.
 *
 * `leaf` is only valid until the next call. It points into the direct map, and
 * the caller is expected to read the entry immediately — which is the whole
 * point of the walk being four dependent loads rather than eight.
 */
static phys_addr_t walk(phys_addr_t pgd, virt_addr_t virt, unsigned level,
            uint64_t **leaf)
{
    static const unsigned pml4_idx_at[5] = { 0, 0, 0, 0, 0 };
    phys_addr_t table = pgd;
    uint64_t *entries;

    (void)pml4_idx_at;
    if (leaf)
        *leaf = NULL;

    /* Descend from the PML4 (level 4) down to but not including `level`. */
    for (unsigned l = 4; l > level; l--) {
        unsigned index;

        entries = phys_to_virt(table);
        switch (l) {
        case 4: index = PML4_ENTRY_OF(virt); break;
        case 3: index = PDPT_ENTRY_OF(virt); break;
        default: index = PD_ENTRY_OF(virt); break;
        }

        uint64_t entry = entries[index];

        if (!(entry & PTE_PRESENT) || (entry & PTE_PS))
            return 0;
        table = entry & PTE_ADDR_MASK;
    }

    if (leaf) {
        entries = phys_to_virt(table);
        *leaf = &entries[PT_ENTRY_OF(virt)];
    }
    return table;
}

/* Debug: walk 4-level page table and dump all PTEs/PDEs */
void vmm_debug_walk(phys_addr_t pgd, virt_addr_t virt)
{
    uint64_t *pml4 = phys_to_virt(pgd);
    unsigned pml4_idx = PML4_ENTRY_OF(virt);
    uint64_t pml4e = pml4[pml4_idx];

    klog(KLOG_DEBUG, "vmm: debug walk va=%lx pml4e=%lx ", (unsigned long)virt, (unsigned long)pml4e);

    if (!(pml4e & PTE_PRESENT)) {
        klog(KLOG_DEBUG, "pml4 not present\n");
        return;
    }

    phys_addr_t pdpt = pml4e & PTE_ADDR_MASK;
    uint64_t *pdpt_entries = phys_to_virt(pdpt);
    unsigned pdpt_idx = PDPT_ENTRY_OF(virt);
    uint64_t pdpte = pdpt_entries[pdpt_idx];

    klog(KLOG_DEBUG, "pdpte=%lx ", (unsigned long)pdpte);

    if (!(pdpte & PTE_PRESENT)) {
        klog(KLOG_DEBUG, "pdpt not present\n");
        return;
    }

    phys_addr_t pd = pdpte & PTE_ADDR_MASK;
    uint64_t *pd_entries = phys_to_virt(pd);
    unsigned pd_idx = PD_ENTRY_OF(virt);
    uint64_t pde = pd_entries[pd_idx];

    klog(KLOG_DEBUG, "pde=%lx ", (unsigned long)pde);

    if (!(pde & PTE_PRESENT)) {
        klog(KLOG_DEBUG, "pd not present\n");
        return;
    }

    if (pde & PTE_PS) {
        klog(KLOG_DEBUG, "large page, phys=%lx\n", (unsigned long)(pde & PTE_ADDR_MASK));
        return;
    }

    phys_addr_t pt = pde & PTE_ADDR_MASK;
    uint64_t *pt_entries = phys_to_virt(pt);
    unsigned pt_idx = PT_ENTRY_OF(virt);
    uint64_t pte = pt_entries[pt_idx];

    klog(KLOG_DEBUG, "pte=%lx pa=%lx\n", (unsigned long)pte, (unsigned long)(pte & PTE_ADDR_MASK));
}

/* ------------------------------------------------- bootstrap mapping ------- */

static void map_direct_map(uint64_t *pml4, phys_addr_t ram_end)
{
    phys_addr_t pdpt = boot_table_alloc();
    uint64_t *pdpt_entries = early_phys(pdpt);
    unsigned gib;

    /* A page directory for each GiB is more than the pool has for a large machine, so
     * without 1 GiB pages the map ends at the minimum. Every 64-bit processor since
     * about 2010 has them. */
    direct_map_bytes = DIRECT_MAP_MIN;
    if (cpu_features.has_1gb_pages)
        direct_map_bytes = MIN(MAX(ALIGN_UP(ram_end, 1ULL << 30), DIRECT_MAP_MIN),
                               DIRECT_MAP_MAX);
    if (direct_map_bytes < ram_end)
        klog(KLOG_WARN, "memory above %llu GiB is not used",
             (unsigned long long)(direct_map_bytes >> 30));
    gib = (unsigned)(direct_map_bytes >> 30);

    /* PML4[256] is 0xFFFF800000000000, the direct map base. */
    pml4[256] = pdpt | PTE_PRESENT | PTE_WRITE;

    /*
     * 1 GiB pages when the CPU has them, 2 MiB otherwise. Both are a
     * deliberate choice over 4 KiB: a 4 GiB machine mapped with 4 KiB pages
     * needs 2048 page-table pages and 2048 TLB entries, so almost every
     * access to ordinary memory would be a page walk. With 2 MiB pages it
     * needs four and four.
     */
    if (cpu_features.has_1gb_pages) {
        for (unsigned i = 0; i < gib; i++)
            pdpt_entries[i] = ((phys_addr_t)i << 30) |
                     PTE_PRESENT | PTE_WRITE | PTE_PS;
        klog(KLOG_INFO, "vmm: direct map 0-%u GiB, 1 GiB pages\n", gib);
        return;
    }

    for (unsigned i = 0; i < gib; i++) {
        phys_addr_t pd = boot_table_alloc();
        uint64_t *entries = early_phys(pd);

        pdpt_entries[i] = pd | PTE_PRESENT | PTE_WRITE;
        for (unsigned j = 0; j < 512; j++)
            entries[j] = (((phys_addr_t)i << 30) +
                      (phys_addr_t)j * (2ULL << 20)) |
                     PTE_PRESENT | PTE_WRITE | PTE_PS;
    }
    klog(KLOG_INFO, "vmm: direct map 0-%u GiB, 2 MiB pages\n", gib);
}

/*
 * The kernel window, at the same place and with the same shape stage2 put it.
 *
 * The window is not an identity map of low physical memory. stage2 copies the
 * image to KERNEL_LANDING_ADDR because INT 13h cannot address above 1 MiB, and
 * maps virtual KERNEL_VIRT_BASE there, so what the tables below describe is
 *
 *    virt KERNEL_VIRT_BASE + off    ->    phys KERNEL_LANDING_ADDR + off
 *
 * Describing it as an identity map is not a simplification that happens to work;
 * it is the failure that is hardest to see. The kernel's entry point is at link
 * offset 0x180, so an identity window resolves it to physical 0x180 -- which is
 * real-mode interrupt vector table, not code. The CPU then executes IVT entries
 * and never faults, because every address in the window resolves to *something*,
 * and the loader has already printed that it is entering long mode. The long
 * comment in stage2.c on the same mapping says the same thing from the other
 * side; that file used to have this bug, and it was the reason nothing printed
 * at all.
 *
 * The page size is 4 KiB for the whole window, which is what stage2 has to use
 * for its first 2 MiB (KERNEL_LANDING_ADDR is 1 MiB-aligned but not
 * 2 MiB-aligned, so a large page cannot name it) and the right choice above
 * that: 2 MiB pages here would make physical 1-17 MiB writable through the
 * window, and pmm believes most of that is free.
 *
 * The window spans 16 MiB of link offset. The loaded image ends at 0x1C8000 and
 * __kernel_stack_top is the same address, so that is over 8x what is reachable
 * now. The further 3 GiB that stage2 additionally maps with large pages is
 * deliberately not reproduced: nothing above the image is reached through the
 * window, since vmalloc and kstack live at VMALLOC_AREA, and vmm_map_page()
 * builds the PDPT entries for that range on first use.
 */
static void map_kernel_window(uint64_t *pml4)
{
    phys_addr_t pdpt = boot_table_alloc();
    phys_addr_t pd = boot_table_alloc();
    uint64_t *pd_entries = early_phys(pd);

    /* PML4 511 covers the entire negative canonical half, which is where the
     * kernel window, vmalloc and kstack all live. Named, not written: stage2
     * fills the same entry from the same definition. */
    pml4[KERNEL_PML4_IDX] = pdpt | PTE_PRESENT | PTE_WRITE;

    /*
     * PDPT 510 is the 1 TiB region KERNEL_VIRT_BASE starts, and it is the
     * single entry that address walks through: PML4 511, PDPT 510, PD 0, PT 0.
     *
     * Getting this wrong does not fault at the write. 511 names a real 1 TiB
     * region one step above the window, so the table reads back fine and every
     * diagnostic passes; the fault arrives on the instruction after the CR3
     * write, delivered through an IDT that has not been installed yet, which
     * makes it a triple fault and looks from the outside like QEMU exiting
     * without a word.
     */
    ((uint64_t *)early_phys(pdpt))[KERNEL_PDPT_IDX] = pd | PTE_PRESENT | PTE_WRITE;

    for (unsigned i = 0; i < KERNEL_WINDOW_PTS; i++) {
        phys_addr_t pt = boot_table_alloc();
        uint64_t *pte = early_phys(pt);

        for (unsigned j = 0; j < 512; j++)
            pte[j] = (KERNEL_LANDING_ADDR +
                  (phys_addr_t)i * (2ULL << 20) +
                  (phys_addr_t)j * PAGE_SIZE) |
                 PTE_PRESENT | PTE_WRITE;
        pd_entries[i] = pt | PTE_PRESENT | PTE_WRITE;
    }

    klog(KLOG_INFO, "vmm: kernel window %#lx-%#lx -> phys %#lx-%#lx, 4 KiB pages\n",
         (unsigned long)KERNEL_VIRT_BASE,
         (unsigned long)(KERNEL_VIRT_BASE +
                 (phys_addr_t)KERNEL_WINDOW_PTS * (2ULL << 20)),
         (unsigned long)KERNEL_LANDING_ADDR,
         (unsigned long)(KERNEL_LANDING_ADDR +
                 (phys_addr_t)KERNEL_WINDOW_PTS * (2ULL << 20)));
}

/* ------------------------------------------------- init --------------------- */

void vmm_init(phys_addr_t ram_end)
{
    phys_addr_t pool_base = kernel_virt_to_phys((virt_addr_t)(uintptr_t)boot_pt_pool);
    uint64_t *pml4;

    pool_next = 0;

    kernel_pgd = boot_table_alloc();
    pml4 = early_phys(kernel_pgd);

    map_direct_map(pml4, ram_end);
    map_kernel_window(pml4);

    klog(KLOG_INFO, "vmm: kernel PML4 at %#lx from %lu pool pages "
         "(#%lx-%#lx)\n", (unsigned long)kernel_pgd,
         (unsigned long)pool_next, (unsigned long)pool_base,
         (unsigned long)(pool_base + sizeof(boot_pt_pool)));
}

void vmm_switch_to_kernel_pgd(void)
{
    /*
     * PAE is what makes the 4-level format selectable, and it is also the bit
     * that turns CR3 into a PML4 pointer rather than a directory pointer.
     */
    write_cr4(read_cr4() | (1ULL << 5));

    /*
     * EFER.NXE enables the NX bit. Without it the bit is reserved, so a page
     * marked non-executable stays executable and the W^X policy appears to
     * work while enforcing nothing — which is worse than not having it,
     * because the page tables say otherwise.
     */
    u64 efer = rdmsr(MSR_EFER);
    if (!(efer & EFER_NXE))
        wrmsr(MSR_EFER, efer | EFER_NXE);

    write_cr3(kernel_pgd);
    cpu_barrier();

    /*
     * The identity view is gone as of the CR3 write above, and this is the one
     * place that knows it. Anything that still holds a low physical address
     * across the switch -- the VGA text buffer, the framebuffer the firmware
     * reported -- has to start resolving it through vmm_boot_ptr(), and the
     * difference is a #PF on the next store rather than a wrong value.
     */
    direct_map_live = true;

    klog(KLOG_INFO, "vmm: CR3 = %#lx, direct map and kernel window live\n",
         (unsigned long)read_cr3());
}

/* ------------------------------------------------- page tables -------------- */

phys_addr_t pt_alloc_zeroed(unsigned count)
{
    phys_addr_t first = 0;

    for (unsigned i = 0; i < count; i++) {
        struct page *p = pmm_alloc_page(0);

        if (!p)
            return first;
        if (!first)
            first = page_to_phys(p);
        memset(phys_to_virt(page_to_phys(p)), 0, PAGE_SIZE);
    }
    return first;
}

void pt_free(phys_addr_t pgd, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        pmm_free_pages(phys_to_page(pgd + (phys_addr_t)i * PAGE_SIZE), 0);
}

/* Build the PD and PT that `virt` needs but does not have yet. */
/*
 * Create whatever intermediate tables an address needs, top down.
 *
 * This used to build a PD and a PT and nothing else, and bailed with -1 if the
 * PDPT was absent. Nothing else in the tree ever created a PDPT or a PML4 entry,
 * so:
 *
 *   - vmalloc() mapped at VMALLOC_AREA = 0xFFFFC00000000000, which is PML4
 *     index **384**. Nothing installed PML4[384] in the kernel PML4, so every
 *     single vmalloc returned NULL. That silently took out vma_alloc() (every
 *     mm_add_vma), kstack_alloc(), and every kmalloc() larger than 4096 --
 *     and it did so by returning failure, not by faulting, so nothing looked
 *     broken until something needed one of them.
 *
 *   - a user address space has PML4[256] and PML4[511] and nothing else, so
 *     PML4[0..255] are zero. Every user address failed the walk, demand paging
 *     returned -ENOMEM, and execve failed at the first write to user memory.
 *
 * The fix is to walk down from the PML4 creating whatever is missing at each
 * level. Supervisor-only, always: a user process must not be able to reach the
 * tables that describe it. User *access* to the pages those tables map is a
 * separate matter, decided per-PTE below.
 */
static int build_missing_tables(phys_addr_t pgd, virt_addr_t virt, bool user)
{
    const unsigned idx[3] = { PML4_ENTRY_OF(virt), PDPT_ENTRY_OF(virt),
                  PD_ENTRY_OF(virt) };
    uint64_t want = PTE_PRESENT | PTE_WRITE | (user ? PTE_USER : 0);
    phys_addr_t table = pgd;

    /*
     * Walk down from the PML4, creating whatever is missing.
     *
     * `user` has to reach every level, not just the leaf. A clear U/S in
     * *any* upper-level entry overrides the U/S in the PTE and makes the whole
     * translation supervisor-only, so a leaf marked PTE_USER underneath
     * supervisor-only tables is still unreachable from ring 3 -- and the only
     * symptom is a #PF on the first user fetch, with error code bit 0 set,
     * which is indistinguishable from a page that is genuinely not present.
     *
     * So an entry that already exists also gets promoted, not just created.
     * Without that, a supervisor-only table built for an early mapping keeps
     * its U/S clear and every user mapping placed under it is dead on arrival,
     * and the mapping that discovers it has no way to tell why.
     *
     * The old code also left U/S clear here on purpose, on the theory that a
     * user process must not be able to reach the tables that describe it. That
     * is not what U/S on an upper-level entry does. It does not gate access to
     * the tables -- those live in kernel memory, behind the kernel window, and
     * their own mapping is what protects them. It gates the *translation*.
     *
     * The loop covers three entries -- PML4, PDPT, PD -- and no more. There
     * are three intermediate tables above the leaf; a fourth level here would
     * point a page-table entry at another page table, and it did: the boot
     * triple-faulted in sched_init before this stopped. The leaf PTE is the
     * caller's to write.
     */
    for (int level = 0; level < 3; level++) {
        uint64_t *slot = &((uint64_t *)phys_to_virt(table))[idx[level]];

        if (!(*slot & PTE_PRESENT)) {
            phys_addr_t fresh = pt_alloc_zeroed(1);

            if (!fresh)
                return -1;
            *slot = fresh | want;
        } else if (user && !(*slot & PTE_USER)) {
            *slot |= PTE_USER;
        }
        table = *slot & PTE_ADDR_MASK;
    }

    if ((read_cr3() & ~0xFFFULL) == pgd)
        tlb_flush_entry(pgd, virt);

    return 0;
}

int vmm_map_page(phys_addr_t pgd, virt_addr_t virt, phys_addr_t phys,
         uint32_t prot)
{
    uint64_t *pte = NULL;
    phys_addr_t table;

    if (virt & (PAGE_SIZE - 1))
        return -1;

    table = walk(pgd, virt, 1, &pte);
    if (!table) {
        if (build_missing_tables(pgd, virt, (prot & VM_USER) != 0))
            return -1;
        table = walk(pgd, virt, 1, &pte);
        if (!table)
            return -1;
    }

    if (*pte & (PTE_PRESENT | PTE_PROTNONE))
        return -1;  /* remapping an occupied PTE is a caller bug, not a
                 * thing to paper over by overwriting */

    *pte = (phys & PTE_ADDR_MASK) | PTE_PRESENT |
           ((prot & VM_WRITE) ? PTE_WRITE : 0) |
           ((prot & VM_USER) ? PTE_USER : 0) |
           ((prot & VM_NOCACHE) ? PTE_PCD | PTE_PWT : 0) |
           ((prot & VM_EXEC) ? 0 : PTE_NX);

    tlb_flush_entry(pgd, virt);
    return 0;
}

phys_addr_t vmm_unmap_page(phys_addr_t pgd, virt_addr_t virt)
{
    uint64_t *pte = NULL;
    phys_addr_t table = walk(pgd, virt, 1, &pte);
    phys_addr_t phys;

    if (!table || !pte ||
        !(*pte & (PTE_PRESENT | PTE_PROTNONE)))
        return 0;
    phys = *pte & PTE_ADDR_MASK;
    *pte = 0;
    tlb_flush_entry(pgd, virt);
    return phys;
}

/*
 * Remove all leaf mappings intersecting [start, end). This walks only page
 * tables that actually exist, so a huge sparse mmap/munmap range does not turn
 * into billions of failed four-level lookups while interrupts are disabled.
 *
 * Returns true when the table has become empty and its parent may free it.
 * Large-page leaves are deliberately retained: user VMAs currently use 4 KiB
 * pages, and splitting a hardware large page requires a separate demotion path.
 */
static bool unmap_table_range(phys_addr_t pgd, phys_addr_t table_phys,
                              unsigned level, virt_addr_t base,
                              virt_addr_t start, virt_addr_t end)
{
    uint64_t *entries = phys_to_virt(table_phys);
    u64 span = 1ULL << (12 + 9 * (level - 1));
    bool empty = true;

    for (unsigned i = 0; i < 512; i++) {
        u64 entry = entries[i];
        virt_addr_t entry_start = base + (u64)i * span;
        virt_addr_t entry_end = entry_start + span;

        if (!entry)
            continue;
        if (entry_end <= start || entry_start >= end) {
            empty = false;
            continue;
        }

        if (level == 1) {
            if (entry & (PTE_PRESENT | PTE_PROTNONE)) {
                entries[i] = 0;
                tlb_flush_entry(pgd, entry_start);
                pmm_free_pages(phys_to_page(entry & PTE_ADDR_MASK), 0);
            } else {
                empty = false;
            }
            continue;
        }

        if (!(entry & PTE_PRESENT) || (entry & PTE_PS)) {
            /* No current user mapping path creates large-page leaves. Do not
             * reinterpret their physical address as a child page table. */
            empty = false;
            continue;
        }

        {
            phys_addr_t child = entry & PTE_ADDR_MASK;
            bool child_empty = unmap_table_range(pgd, child, level - 1,
                                                  entry_start, start, end);
            if (child_empty) {
                entries[i] = 0;
                pmm_free_pages(phys_to_page(child), 0);
            } else {
                empty = false;
            }
        }
    }

    return empty;
}

int vmm_unmap_range(phys_addr_t pgd, virt_addr_t start, virt_addr_t end)
{
    if (!pgd || end <= start ||
        !IS_ALIGNED(start, PAGE_SIZE) || !IS_ALIGNED(end, PAGE_SIZE))
        return -EINVAL;

    (void)unmap_table_range(pgd, pgd, 4, 0, start, end);
    return 0;
}

int vmm_protect_page(phys_addr_t pgd, virt_addr_t virt, uint32_t prot)
{
    uint64_t *pte = NULL;
    phys_addr_t table = walk(pgd, virt, 1, &pte);
    uint64_t old, entry;
    phys_addr_t phys;

    if (!table || !pte)
        return 0;
    old = *pte;
    if (!(old & (PTE_PRESENT | PTE_PROTNONE)))
        return 0;

    phys = old & PTE_ADDR_MASK;
    if (!(prot & (VM_READ | VM_WRITE | VM_EXEC))) {
        /*
         * x86 has no read-disable bit. A non-present entry prevents all
         * accesses; PTE_PROTNONE retains the physical frame so later mprotect
         * can restore access without losing the page contents.
         */
        entry = phys | PTE_PROTNONE;
    } else {
        entry = phys | PTE_PRESENT |
                ((prot & VM_WRITE) ? PTE_WRITE : 0) |
                ((prot & VM_USER) ? PTE_USER : 0) |
                ((prot & VM_EXEC) ? 0 : PTE_NX) |
                (old & (PTE_ACCESSED | PTE_DIRTY));
    }

    *pte = entry;
    tlb_flush_entry(pgd, virt);
    return 0;
}

int vmm_lookup_page(phys_addr_t pgd, virt_addr_t virt, phys_addr_t *phys,
            uint64_t **leaf)
{
    uint64_t *pte = NULL;
    phys_addr_t table = walk(pgd, virt, 1, &pte);

    if (leaf)
        *leaf = pte;
    if (!table || !pte || !(*pte & PTE_PRESENT)) {
        if (phys)
            *phys = 0;
        return 0;
    }
    if (phys)
        *phys = (*pte) & PTE_ADDR_MASK;
    return 1;
}

phys_addr_t vmm_translate(phys_addr_t pgd, virt_addr_t virt, uint64_t **leaf)
{
    phys_addr_t phys = 0;

    vmm_lookup_page(pgd, virt, &phys, leaf);
    return phys;
}

phys_addr_t kernel_ptr_to_phys(const void *ptr)
{
    virt_addr_t virt = (virt_addr_t)(uintptr_t)ptr;
    phys_addr_t page;

    if (virt >= PHYS_DIRECT_MAP && virt < PHYS_DIRECT_MAP + direct_map_bytes)
        return virt_to_phys_direct(virt);
    if (!vmm_lookup_page(kernel_pgd, virt, &page, NULL))
        return 0;
    return page + (virt & (PAGE_SIZE - 1));
}

/* ------------------------------------------------- device memory ----------- */

/* Addresses are handed out once and never again. The window has 64 GiB, and a
 * pointer that outlives mmio_unmap() faults instead of reaching another device. */
static virt_addr_t mmio_next = VMM_MMIO_BASE;
static spinlock_t mmio_lock = SPINLOCK_INIT;

volatile void *mmio_map(phys_addr_t phys, size_t size)
{
    size_t offset = phys & (PAGE_SIZE - 1);
    size_t span = ALIGN_UP(offset + size, PAGE_SIZE);
    virt_addr_t base;
    u64 flags;

    if (!size)
        return NULL;
    flags = spinlock_irqsave(&mmio_lock);
    base = mmio_next;
    if (span < size || span > VMM_MMIO_END - base)
        base = 0;
    for (size_t off = 0; base && off < span; off += PAGE_SIZE) {
        if (vmm_map_page(kernel_pgd, base + off, phys - offset + off,
                         VM_READ | VM_WRITE | VM_NOCACHE)) {
            mmio_unmap((volatile void *)(uintptr_t)base, off);
            base = 0;
        }
    }
    if (base)
        mmio_next = base + span;
    spinlock_unlock_irqrestore(&mmio_lock, flags);
    return base ? (volatile void *)(uintptr_t)(base + offset) : NULL;
}

void mmio_unmap(volatile void *addr, size_t size)
{
    virt_addr_t virt = (virt_addr_t)(uintptr_t)addr;
    virt_addr_t base = virt & ~(virt_addr_t)(PAGE_SIZE - 1);

    if (!addr)
        return;
    for (virt_addr_t at = base; at < virt + size; at += PAGE_SIZE)
        vmm_unmap_page(kernel_pgd, at);
}

/* ------------------------------------------------- interrupt stack --------- */

void *irq_stack_top(void)
{
    return (void *)__kernel_stack_top;
}
