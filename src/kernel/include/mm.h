/*
 * mm.h - the address space of a process: what is mapped where (mm.c), page faults
 * (fault.c), and how the kernel gets to the memory of a process (user.c).
 */
#ifndef MM_H
#define MM_H

#include <list.h>
#include <spinlock.h>
#include <types.h>

struct file;

/* The end of the user half without its last page: a system call at the end of that would return
 * to an address that is not canonical, for which Intel CPUs fault in the kernel. */
#define USER_ADDRESS_MAX 0x00007ffffffff000ULL

/* vma.prot: what is allowed. The first three are the PROT_* of mmap(2). */
#define VM_READ    0x1u
#define VM_WRITE   0x2u
#define VM_EXEC    0x4u
#define VM_USER    0x8u
#define VM_NOCACHE 0x10u        /* device memory: every access reaches the device */

/* For mm_map() only. Without one of these, `addr` is a hint. */
#define VM_FIXED     0x0100u    /* exactly at `addr`, instead of what is there */
#define VM_NOREPLACE 0x0200u    /* exactly at `addr`, if nothing is there */

/* vma.flags: others see what is written there, and it gets to the file. Needs a file. */
#define VM_SHARED    0x0400u
#define VM_LOCKED    0x0800u    /* by mlock(2): the pages are there, and stay */
#define VM_STACK     0x1000u    /* of the first thread. Its limit counts on each new page. */

/* The stack of the first thread ends here. The page above it stays free, so that running off
 * that end is a fault. */
#define USER_STACK_TOP 0x00007ffffffff000ULL
#define USER_STACK_MAX (1ULL << 30)

/* A range of addresses with the same properties. */
struct vma {
    virt_addr_t start;
    virt_addr_t end;            /* the first address after it */
    uint32_t prot;              /* VM_READ and so on */
    uint32_t flags;
    struct file *file;          /* what is there, with a reference. NULL: memory */
    u64 offset;                 /* of `start` in the file */
    struct list_head list;
};

static inline u64 vma_file_offset(const struct vma *v, virt_addr_t addr)
{
    return v->offset + (addr - v->start);
}

struct address_space {
    phys_addr_t pgd;            /* the top level of the page tables */
    spinlock_t lock;
    spinlock_t brk_lock;        /* one brk() at a time */
    struct list_head vma_list;  /* by address */
    volatile s32 refcount;      /* tasks that use it */
    struct list_head all_node;  /* of all address spaces (filemap.c) */

    virt_addr_t start_code, end_code;
    virt_addr_t start_data, end_data;
    virt_addr_t start_brk, brk;
    virt_addr_t stack_top;
    virt_addr_t arg_start, arg_end;     /* the strings that execve() was given */
    virt_addr_t env_start, env_end;
    struct file *exe;           /* the program, or NULL if it was not in a file */
    virt_addr_t mmap_base;      /* mmap uses addresses from here */
    virt_addr_t mmap_next;      /* and looks for a place from here on first */
    u64 resident;               /* pages that are mapped, and the most there ever were */
    u64 resident_peak;
};

struct address_space *mm_create(void);
void mm_get(struct address_space *mm);
void mm_put(struct address_space *mm);

/* A copy for a new process. Pages are shared until one of the two writes to them. */
struct address_space *mm_fork(struct address_space *mm);

/* How much is mapped, in pages. */
struct mm_usage {
    u64 mapped;
    u64 resident;               /* what is in memory */
    u64 resident_peak;          /* the most that ever was */
    u64 shared;                 /* of that, in shared mappings */
    u64 code;                   /* mapped, and executable */
    u64 locked;
    u64 data;                   /* what RLIMIT_DATA is about */
};
void mm_get_usage(struct address_space *mm, struct mm_usage *out);

/* vmm_map_page() and vmm_unmap_range() for a process, which count the pages. The caller holds
 * mm->lock, if others can use `mm` already. */
int mm_map_page(struct address_space *mm, virt_addr_t virt, phys_addr_t phys, uint32_t prot);
void mm_unmap_pages(struct address_space *mm, virt_addr_t start, virt_addr_t end);

/* The area with `addr`, or NULL. The caller holds mm->lock. */
struct vma *mm_find_vma(struct address_space *mm, virt_addr_t addr);
/* The same, or else the next area after it. */
struct vma *mm_vma_from(struct address_space *mm, virt_addr_t addr);

/*
 * Ranges. `start` and `end` have to be page aligned (-EINVAL), lengths are rounded up.
 * mm_map() returns the address, and mm_remap() too. Something missing in the range is
 * -ENOMEM, except for mm_unmap(), and so is more than the limits of the process allow.
 * mm_protect() returns -EACCES if it would make a file
 * writable that is not.
 */
long mm_map(struct address_space *mm, virt_addr_t addr, size_t len, uint32_t prot,
            uint32_t flags);
/* The same for a file, which gets one more reference. `offset` is page aligned. */
long mm_map_file(struct address_space *mm, virt_addr_t addr, size_t len, uint32_t prot,
                 uint32_t flags, struct file *file, u64 offset);
int mm_unmap(struct address_space *mm, virt_addr_t start, virt_addr_t end);
int mm_protect(struct address_space *mm, virt_addr_t start, virt_addr_t end, uint32_t prot);
/* Forget the contents. The next access finds zeroes. */
int mm_discard(struct address_space *mm, virt_addr_t start, virt_addr_t end);
bool mm_is_mapped(struct address_space *mm, virt_addr_t start, virt_addr_t end);
/* mlock(2) and munlock(2). -EAGAIN if that is more than the process may lock. */
int mm_set_locked(struct address_space *mm, virt_addr_t start, virt_addr_t end, bool locked);
/* Write what was changed in shared mappings to their files, all of it. */
int mm_sync(struct address_space *mm, virt_addr_t start, virt_addr_t end);
/* Change the length, and move it if that is allowed and needed, or to `to` if that is
 * not 0. All of it has to be one area (-EFAULT). */
long mm_remap(struct address_space *mm, virt_addr_t from, size_t old_len, size_t new_len,
              bool may_move, virt_addr_t to);

/* ----------------------------------------------------------------- fault.c --- */

/*
 * Get the page for an access: `error_code` says which, as the processor does (PF_*).
 * Returns 0 if the access can be tried again, -EFAULT if nothing is mapped there,
 * -EACCES if that is not allowed, and -ENOMEM. If a file is mapped there, also -ENXIO
 * behind its end, and the error of the filesystem.
 *
 * `mm` need not be the one that is in use: execve() fills a new one.
 */
long mm_handle_fault(struct address_space *mm, virt_addr_t addr, uint64_t error_code);

/* The address space of the running task, if the processor uses it, or NULL. */
struct address_space *current_mm(void);

/* What a word in memory is, whatever address a process has it at: the same for two
 * processes if they share the memory. */
struct mm_word {
    const void *object;
    u64 offset;
};
struct mm_word mm_word_at(struct address_space *mm, virt_addr_t addr);

/* ------------------------------------------------------------------ user.c --- */

/* Whether addresses can belong to a process. Nothing may be mapped there. */
bool user_range_ok(struct address_space *mm, u64 addr, size_t len);

/*
 * Copy from and to a process. A program can pass any address, so nothing else in the
 * kernel may use one. They return `n`, or -EFAULT if a part of it is not there or not
 * allowed; a part may have been copied then.
 */
long copy_from_user(void *dst, u64 src, size_t n);
long copy_to_user(u64 dst, const void *src, size_t n);
long copy_to_mm(struct address_space *mm, u64 dst, const void *src, size_t n);
long copy_from_mm(struct address_space *mm, void *dst, u64 src, size_t n);

/* If the number at `addr` of the current process is `*old`, make it `value`. `*old` becomes
 * what was there. 0, or -EFAULT. */
long user_cmpxchg(u64 addr, u32 *old, u32 value);

/* Returns the length of the string, -EFAULT, or -ENAMETOOLONG if it has no end within
 * `max` bytes. Then `dst` has what fits. */
long copy_string_from_user(char *dst, u64 src, size_t max);

/* Make sure that a later copy_to_user() works, before something that cannot be undone.
 * 0, or -EFAULT. */
long user_write_range_prepare(struct address_space *mm, u64 addr, size_t len);

/* Fill in a part of an address space that no task uses yet, whatever its protection is.
 * 0, or -ENOMEM. */
long mm_fill(struct address_space *mm, virt_addr_t addr, const void *src, size_t len,
             uint32_t prot);

#endif /* MM_H */
