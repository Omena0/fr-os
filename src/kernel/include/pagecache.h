/*
 * pagecache.h - the contents of files that are in memory.
 *
 * Each inode has a struct page_cache with pages of PAGE_SIZE bytes, by their number in the
 * file. read(2), write(2) and mmap(2) all use the same pages. A filesystem moves them
 * between the memory and its storage with read_pages and write_pages (vfs.h), and has no
 * other copy of file data. One without write_pages keeps its files here for good.
 *
 * A page that nobody uses stays for the next reader. When memory gets short, the pages
 * that were not used for the longest time go. A changed page is dirty until it is written,
 * which the filesystem decides about: see pagecache_write_super().
 *
 * There is no lock here. Everything runs under vfs_lock().
 */
#ifndef PAGECACHE_H
#define PAGECACHE_H

#include <list.h>
#include <radix.h>
#include <types.h>

struct page;
struct vfs_inode;
struct vfs_super;

/* The most pages that one call of read_pages or write_pages gets. */
#define PAGECACHE_RUN 32u

/* struct cached_page.flags */
#define CACHED_VALID 0x1u       /* the contents are those of the file */
#define CACHED_DIRTY 0x2u       /* and the storage has older ones */
#define CACHED_WRITABLE 0x4u    /* dirty, and a process can write to it at any time */

struct cached_page {
    u8 *data;
    struct page *page;          /* the memory of `data`. A process with a mapping counts
                                 * as a user of it */
    struct vfs_inode *inode;
    u64 index;                  /* data[0] is at index * PAGE_SIZE in the file */
    u32 refs;
    u32 flags;
    struct list_head lru;       /* of all pages that can go, the oldest first */
    struct list_head dirty;     /* of the inode */
};

/* The part of an inode. All zero is an empty one. */
struct page_cache {
    struct radix_tree pages;
    u32 count;
    struct list_head dirty;
    struct list_head dirty_inodes;      /* of the superblock, if `dirty` is not empty */
    u64 read_next;              /* where a sequential read goes on */
    u64 read_ahead;             /* and the end of what was read for it already */
};

void pagecache_init(struct vfs_inode *in);

/* ------------------------------------------------- for read and write ------- */

/* What inode_ops.read does, for a filesystem with read_pages or without storage. */
ssize_t pagecache_read(struct vfs_inode *in, u64 off, void *buf, size_t len);

/* Copy to pages that the caller holds, `pages[0]` being the one with `off`, and mark them
 * dirty. The file gets longer if it ends before. */
void pagecache_copy_in(struct vfs_inode *in, struct cached_page **pages, u64 off,
                       const void *buf, size_t len);

/* Zero a range, which ends at the end of the file at the latest. Pages that are in it as
 * a whole are dropped, so the storage has to read as zeroes before they come back. */
int pagecache_zero(struct vfs_inode *in, u64 from, u64 to);

/* For a filesystem that writes at once: `len` bytes of the file have changed. This gets
 * them into the pages that there are, and makes the file longer. */
void pagecache_update(struct vfs_inode *in, u64 off, const void *buf, size_t len);

/* Change the size of the file, and forget or zero what is behind it. An error is only
 * possible when it gets shorter, and then nothing has changed. */
int pagecache_resize(struct vfs_inode *in, u64 size);

/* Call this before a change, when nothing is held: it writes something back if too much is
 * dirty. */
void pagecache_balance(void);

/* ------------------------------------------------------- single pages ------- */

/* Hold a page with the contents of the file. Behind the end it is zero. */
int pagecache_get(struct vfs_inode *in, u64 index, struct cached_page **out);

/* The same for a page that will be written as a whole. It may have anything in it, and is
 * forgotten if it does not get dirty. */
int pagecache_get_new(struct vfs_inode *in, u64 index, struct cached_page **out);

/* The page for an access to a mapping. Behind the end of the file it is -ENXIO. */
int pagecache_fault(struct vfs_inode *in, u64 index, struct cached_page **out);
/* A process is about to get the page for writing. */
int pagecache_make_writable(struct cached_page *p);

void pagecache_put(struct cached_page *p);      /* NULL is allowed */
void pagecache_dirty(struct cached_page *p);

/* ------------------------------------------------------ all of a file ------- */

/* Write what is dirty. Returns the first error, and then the rest is still dirty. */
int pagecache_write(struct vfs_inode *in);
int pagecache_write_super(struct vfs_super *sb);

/* Forget everything, also what is dirty. Nobody may hold a page. */
void pagecache_drop(struct vfs_inode *in);

/* The file may have changed without us: forget the pages that nobody has mapped. */
void pagecache_forget(struct vfs_inode *in);

/* ------------------------------------------------------------- memory -------- */

struct pagecache_stats {
    u64 pages;                  /* all of them */
    u64 dirty;
    u64 pinned;                 /* of files that are only in memory */
};
void pagecache_get_stats(struct pagecache_stats *stats);

/* How many pages files that are only in memory can still get. */
u64 pagecache_room(void);

/* For whoever is about to use memory, and can wait: free some of the cache if there is
 * little memory left, or in any case if `now` is set. Returns whether it did. */
bool pagecache_make_free(bool now);

#endif /* PAGECACHE_H */
