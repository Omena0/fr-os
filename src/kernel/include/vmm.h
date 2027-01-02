/*
 * vmm.h — virtual memory manager.
 *
 * The kernel runs in the higher half at 0xFFFFFFFF80000000 and keeps a direct
 * map of all physical memory at 0xFFFF800000000000. Everything below is built
 * on two primitives: given a physical address, produce a virtual one (always
 * possible, through the direct map), and given a virtual address in a user
 * address space, find its frame.
 *
 * The direct map uses 2 MiB pages, and 1 GiB pages where the firmware supports
 * them. This is a deliberate performance choice rather than an incidental one:
 * a 4 GiB machine mapped with 4 KiB pages needs 2048 page-table pages and 2048
 * TLB entries; with 2 MiB pages it needs 2 page-table pages and 2 TLB entries.
 * The page-table savings are real memory; the TLB savings are the difference
 * between a page walk on most memory accesses and almost none.
 *
 * User address spaces are 4-level (or 5-level where supported) with their own
 * PML4. The kernel's own PML4 entries are shared with a user PML4 so that a
 * process running in ring 3 can still reach kernel code for a syscall entry:
 * on a syscall the CPU switches to the kernel PML4, and having the entries
 * already present avoids a per-syscall page-table swap cost beyond the CR3 load
 * itself.
 */
#ifndef VMM_H
#define VMM_H

#include <boot.h>
#include <mm.h>
#include <types.h>
#include <spinlock.h>
#include <pmm.h>

/* Page table entry bits. */
#define PTE_PRESENT     (1ULL << 0)
#define PTE_WRITE       (1ULL << 1)
#define PTE_USER        (1ULL << 2)
#define PTE_PWT         (1ULL << 3)   /* write-through */
#define PTE_PCD         (1ULL << 4)   /* cache disabled */
#define PTE_ACCESSED    (1ULL << 5)
#define PTE_DIRTY       (1ULL << 6)
#define PTE_PS          (1ULL << 7)   /* large page (2 MiB in a PD) */
#define PTE_GLOBAL      (1ULL << 8)
#define PTE_NX          (1ULL << 63)
#define PTE_ADDR_MASK   0x000FFFFFFFFFF000ULL
#define PTE_PROTNONE    (1ULL << 9) /* software marker for retained inaccessible pages */

/* Kernel virtual memory layout, matching src/kernel/link.ld and boot.h. */
#define VMM_KERNEL_BASE    PHYS_DIRECT_MAP
#define VMM_VMALLOC_BASE   VMALLOC_AREA
#define VMM_VMALLOC_END    0xFFFFC00100000000ULL
#define VMM_MMIO_BASE      0xFFFFC00100000000ULL   /* see mmio_map() */
#define VMM_MMIO_END       0xFFFFC01100000000ULL
/* Modules are less than 2 GiB from the kernel, so that both can call each other. */
#define VMM_MODULE_BASE    KERNEL_VIRT_END
#define VMM_MODULE_END     (VMM_MODULE_BASE + (512ULL << 20))

/*
 * Initialise the kernel's own address space: build a PML4, map the direct map, map the
 * kernel image, and switch CR3 to it.
 *
 * Must run before anything else allocates or touches a large array, because the
 * moment CR3 is replaced the stage2 bootstrap tables are gone. `ram_end` is the end of
 * the highest usable memory.
 */
void vmm_init(phys_addr_t ram_end);

/* Where the direct map ends. All physical memory below can be reached with
 * phys_to_virt(), and the page allocator ignores what is above. */
phys_addr_t vmm_direct_map_end(void);

/* Switch the current CPU to the kernel's master PML4. Called on every CPU
 * during bring-up. */
void vmm_switch_to_kernel_pgd(void);

/*
 * The kernel's master PML4 (physical address). Exported once the static was
 * relaxed in vmm.c so mm_create() can name it directly instead of reading CR3,
 * which during a syscall is the *process's* PML4, not the kernel's.
 */
extern phys_addr_t kernel_pgd;

/*
 * Physical to virtual through the direct map. This is a pure computation, not a
 * lookup, which is what makes it usable from contexts where taking a lock is not
 * allowed.
 */
static inline void *phys_to_virt(phys_addr_t phys)
{
    return (void *)(PHYS_DIRECT_MAP + phys);
}

static inline phys_addr_t virt_to_phys_direct(virt_addr_t virt)
{
    return virt - PHYS_DIRECT_MAP;
}

/*
 * A pointer to a fixed low physical address, in whichever map is live.
 *
 * Before vmm_switch_to_kernel_pgd() the bootloader's identity view of the low
 * 4 GiB is still installed, so a physical address is already a usable virtual
 * address. After the CR3 write that view is gone and the direct map is the
 * only route to the same bytes. Nothing in the kernel holds a low physical
 * address across the switch for long -- the VGA text buffer and the framebuffer
 * the firmware reported are the two that do -- and using the wrong map is a
 * #PF on the next store to it, and only on the next store.
 */
void *vmm_boot_ptr(phys_addr_t phys);

/*
 * Convert a kernel *link* address to its physical address.
 *
 * This is not virt_to_phys_direct(), and using the wrong one is a silent
 * failure rather than a fault. The direct map starts at 0xFFFF800000000000 and
 * the kernel window at 0xFFFFFFFF80000000; the two are 8 exabytes apart, so
 * subtracting the wrong base yields a plausible-looking physical address that is
 * nowhere near the machine. Only the physical range the kernel window covers is
 * aliased by it, so this is valid for the kernel image and nothing else.
 *
 * The offset is KERNEL_LANDING_ADDR, not zero. The window is not an identity
 * map of low memory: stage2 cannot address above 1 MiB with INT 13h, so the
 * image is copied to KERNEL_LANDING_ADDR before paging exists, and virtual
 * KERNEL_VIRT_BASE is mapped there. Subtracting KERNEL_VIRT_BASE on its own is
 * exactly the assumption that the window and the image share a base, which they
 * do virtually and not physically, and it puts every result 1 MiB below the page
 * that holds it: the bootstrap page tables land 1 MiB low, and pmm_init() is
 * handed the address of an E820 copy that is not where this kernel's copy is.
 */
static inline phys_addr_t kernel_virt_to_phys(virt_addr_t virt)
{
    return (virt - KERNEL_VIRT_BASE) + KERNEL_LANDING_ADDR;
}

/* The physical address behind any kernel pointer: the direct map, the kernel image,
 * vmalloc or a stack. 0 if nothing is mapped there. Only the page that holds `ptr` is
 * known to be contiguous. */
phys_addr_t kernel_ptr_to_phys(const void *ptr);

/* -------------------------------------------------------- device memory ----- */

/*
 * Map `size` bytes of device registers at `phys`, uncached. Neither has to be page
 * aligned. NULL if there is no memory for the page tables. mmio_unmap() takes what
 * mmio_map() returned, with the same size.
 */
volatile void *mmio_map(phys_addr_t phys, size_t size);
void mmio_unmap(volatile void *addr, size_t size);

/* ------------------------------------------------------------- vmalloc ----- */

/*
 * Kernel memory of any size, rounded up to pages, in a window of addresses of its own
 * (vmalloc.c). The pages are not next to each other in physical memory. The page after the
 * end is not mapped.
 */
void *vmalloc(size_t size);
void *vmalloc_module(size_t size);      /* between VMM_MODULE_BASE and VMM_MODULE_END */
void vfree(void *addr);                 /* of either */

/* Kernel stacks come from there, so one that overflows faults. */
void *kstack_alloc(size_t size);
void kstack_free(void *stack);

/* ---------------------------------------------------------- page tables --- */

/* An empty page table, or 0. */
phys_addr_t pt_alloc(void);
void pt_free(phys_addr_t table);

/* Map one page that is not mapped yet. Returns -1 if it is, or without memory. */
int vmm_map_page(phys_addr_t pgd, virt_addr_t virt, phys_addr_t phys, uint32_t prot);

/* Returns the frame that was mapped, or 0. */
phys_addr_t vmm_unmap_page(phys_addr_t pgd, virt_addr_t virt);

/*
 * The pages of a process in a range. Each mapping counts as one user of the page
 * (page_get()). The caller holds the lock of the address space.
 */
u64 vmm_unmap_range(phys_addr_t pgd, virt_addr_t start, virt_addr_t end);   /* how many */
void vmm_protect_range(phys_addr_t pgd, virt_addr_t start, virt_addr_t end, uint32_t prot);
/* How many pages there are. */
u64 vmm_count_range(phys_addr_t pgd, virt_addr_t start, virt_addr_t end);
/* Map the same pages in `to`. Neither of the two can write to them afterwards, so that the
 * first write is a page fault. -ENOMEM can leave a part done. */
int vmm_share_range(phys_addr_t to, phys_addr_t from, virt_addr_t start, virt_addr_t end);
/* The new range has to be empty. On -ENOMEM nothing has moved. */
int vmm_move_range(phys_addr_t pgd, virt_addr_t from, virt_addr_t to, size_t size);

/*
 * Whether `virt` is mapped, and to which frame. `leaf` gets the entry, or NULL if there is
 * no table for it. Kernel addresses resolve too, so an address that a program passed has
 * to be compared with USER_ADDRESS_MAX first.
 */
bool vmm_lookup_page(phys_addr_t pgd, virt_addr_t virt, phys_addr_t *phys, uint64_t **leaf);

/* --------------------------------------------------------------- kmalloc --- */

/*
 * General kernel allocator. Objects up to 4 KiB come from the SLAB caches,
 * larger ones from vmalloc. The cutoff is the largest power-of-two class in
 * docs/src/memory/slab-allocator.md. A hypothetical 8 KiB class would need a
 * 32 KiB slab to hold more than one object, so every such allocation would cost
 * four times its own size; vmalloc is the better path for objects that large.
 */
/* Bring up the SLAB caches. Must run after pmm_init(), since the first slab
 * request allocates buddy pages, and before the first kmalloc(). */
void kmalloc_init(void);

void *kmalloc(size_t size);
void *kmalloc_zeroed(size_t size);
void *kcalloc(size_t n, size_t size);
void *krealloc(void *ptr, size_t old_size, size_t new_size);
void kfree(void *ptr, size_t size);
char *kstrdup(const char *s);

/* Statistics, for the observability interface. */
void kmalloc_stats(u64 *allocs, u64 *frees, u64 *bytes_in_use);

/* Flush the TLB entry for `virt` from `pgd`'s address space if the current
 * CR3 shares the top-level table with it (i.e. the translation is live). */
void vmm_tlb_flush_entry(phys_addr_t pgd, virt_addr_t virt);

/* The base of the current CPU's interrupt stack. */
void *irq_stack_top(void);

#endif /* VMM_H */
