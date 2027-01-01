/*
 * filemap.c - files in the memory of processes.
 *
 * A process gets the pages of the page cache themselves. With MAP_PRIVATE they are never
 * writable, so the first write gets a copy of the page (fault.c). With MAP_SHARED, the
 * first write asks the filesystem for a place on the disk, and the page is dirty from then
 * on. Writing it back takes the permission to write away again, so that the next change is
 * noticed too.
 *
 * The page cache has to find the processes for that, and when a file gets shorter. It looks
 * through all address spaces, which is only needed for pages that somebody has mapped.
 *
 * Locks: vfs_lock(), then that of the list of address spaces, then mm->lock.
 */
#include <filemap.h>
#include <interrupt.h>
#include <mm.h>
#include <pagecache.h>
#include <pmm.h>
#include <process.h>
#include <types.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>
#include <vfs.h>
#include <vmm.h>

static struct list_head all_mms = LIST_HEAD_INIT(all_mms);
static spinlock_t all_mms_lock = SPINLOCK_INIT;

void filemap_add_mm(struct address_space *mm)
{
    u64 flags = spinlock_irqsave(&all_mms_lock);

    list_add_tail(&mm->all_node, &all_mms);
    spinlock_unlock_irqrestore(&all_mms_lock, flags);
}

void filemap_remove_mm(struct address_space *mm)
{
    u64 flags = spinlock_irqsave(&all_mms_lock);

    list_del(&mm->all_node);
    spinlock_unlock_irqrestore(&all_mms_lock, flags);
}

bool filemap_can_write(const struct file *f)
{
    return (f->f_flags & O_ACCMODE) == O_RDWR && vfs_file_inode(f)->i_ops->make_writable;
}

/* ---------------------------------------------------------- page faults ------ */

/* Give the page to the process. Meanwhile another thread can have changed everything. Then
 * nothing happens here, and the next try finds out what it is now. */
static long map_page(struct address_space *mm, virt_addr_t virt, const struct file *file,
                     const struct cached_page *p, bool write)
{
    phys_addr_t frame = page_to_phys(p->page);
    const struct vma *v;
    uint64_t *pte;
    u64 flags = spinlock_irqsave(&mm->lock);
    long rc = 0;

    v = mm_find_vma(mm, virt);
    if (!v || v->file != file || vma_file_offset(v, virt) != p->index << PAGE_SHIFT ||
        (write && (!(v->flags & VM_SHARED) || !(v->prot & VM_WRITE))))
        goto out;
    if (!vmm_lookup_page(mm->pgd, virt, NULL, &pte)) {
        page_get(p->page);
        if (vmm_map_page(mm->pgd, virt, frame,
                         write ? v->prot : v->prot & ~VM_WRITE) != 0) {
            page_put(p->page);
            rc = -ENOMEM;
        }
    } else if (write && (*pte & PTE_ADDR_MASK) == frame) {
        *pte |= PTE_WRITE;
        vmm_tlb_flush_entry(mm->pgd, virt);
    }
out:
    spinlock_unlock_irqrestore(&mm->lock, flags);
    return rc;
}

long filemap_fault(struct address_space *mm, virt_addr_t virt, struct file *file, u64 offset,
                   bool write)
{
    struct cached_page *p = NULL;
    long rc;

    vfs_lock();
    if (write)
        pagecache_balance();
    rc = pagecache_fault(vfs_file_inode(file), offset >> PAGE_SHIFT, &p);
    if (rc == 0 && write)
        rc = pagecache_make_writable(p);
    if (rc == 0)
        rc = map_page(mm, virt, file, p, write);
    pagecache_put(p);
    vfs_unlock();
    return rc;
}

/* ------------------------------------------------------- for the page cache -- */

/* Call `change` for each part of an area that has pages [first, end) of the file. */
static void for_each_mapping(const struct vfs_inode *in, u64 first, u64 end,
                             void (*change)(struct address_space *mm, const struct vma *v,
                                            virt_addr_t from, virt_addr_t to))
{
    struct address_space *mm;
    u64 flags = spinlock_irqsave(&all_mms_lock);

    list_for_each_entry(mm, &all_mms, all_node) {
        const struct vma *v;

        spinlock_acquire(&mm->lock);
        list_for_each_entry(v, &mm->vma_list, list) {
            u64 start = v->offset >> PAGE_SHIFT, pages = (v->end - v->start) >> PAGE_SHIFT;
            u64 from = MAX(first, start), to = MIN(end, start + pages);

            if (v->file && vfs_file_inode(v->file) == in && from < to)
                change(mm, v, v->start + ((from - start) << PAGE_SHIFT),
                       v->start + ((to - start) << PAGE_SHIFT));
        }
        spinlock_release(&mm->lock);
    }
    spinlock_unlock_irqrestore(&all_mms_lock, flags);
}

static void unmap(struct address_space *mm, const struct vma *v, virt_addr_t from,
                  virt_addr_t to)
{
    (void)v;
    vmm_unmap_range(mm->pgd, from, to);
}

static void write_protect(struct address_space *mm, const struct vma *v, virt_addr_t from,
                          virt_addr_t to)
{
    if (v->flags & VM_SHARED)
        vmm_protect_range(mm->pgd, from, to, v->prot & ~VM_WRITE);
}

void filemap_unmap(const struct vfs_inode *in, u64 first, u64 end)
{
    for_each_mapping(in, first, end, unmap);
}

void filemap_write_protect(const struct vfs_inode *in, u64 first, u64 end)
{
    for_each_mapping(in, first, end, write_protect);
}

/* ------------------------------------------------------------- msync -------- */

int mm_sync(struct address_space *mm, virt_addr_t start, virt_addr_t end)
{
    int result = 0;

    while (start < end) {
        struct file *file = NULL;
        u64 flags = spinlock_irqsave(&mm->lock);
        const struct vma *v = mm_vma_from(mm, start);
        int rc = 0;

        if (!v || v->start > start)
            result = result ? result : -ENOMEM;
        if (v && v->start < end && (v->flags & VM_SHARED)) {
            file = v->file;
            file_get(file);
        }
        start = v ? v->end : end;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        if (file)
            rc = vfs_fsync_inode(vfs_file_inode(file));
        file_put(file);
        if (rc < 0)
            return rc;
    }
    return result;
}
