/*
 * filemap.h - files in the memory of processes: what page faults, the page cache and the
 * address spaces need of each other. See filemap.c.
 */
#ifndef FILEMAP_H
#define FILEMAP_H

#include <mm.h>

struct file;
struct vfs_inode;

/* Every address space is in a list while it exists. */
void filemap_add_mm(struct address_space *mm);
void filemap_remove_mm(struct address_space *mm);

/* Whether a shared mapping of the file can be writable. */
bool filemap_can_write(const struct file *f);

/* Map the page at `offset` of the file, writable with `write`. Returns 0 if the access can
 * be tried again, or why there is no such page: -ENXIO behind the end of the file. The
 * caller holds a reference to the file, and no lock. */
long filemap_fault(struct address_space *mm, virt_addr_t virt, struct file *file, u64 offset,
                   bool write);

/* For the page cache, under vfs_lock(): take the pages [first, end) of a file away from all
 * processes, or only the permission to write to them. They get it back with a fault. */
void filemap_unmap(const struct vfs_inode *in, u64 first, u64 end);
void filemap_write_protect(const struct vfs_inode *in, u64 first, u64 end);

#endif /* FILEMAP_H */
