/*
 * pagecache.c - the contents of files that are in memory. See pagecache.h.
 */
#include <export.h>
#include <filemap.h>
#include <kstring.h>
#include <pagecache.h>
#include <pmm.h>
#include <uapi/errno.h>
#include <vmm.h>
#include "internal.h"

/* A program that reads from start to end gets the pages in pieces of this size, and at
 * least one piece ahead. */
#define READ_AHEAD PAGECACHE_RUN

/* The cache takes the memory that nobody else needs, and leaves this part of it free. */
#define FREE_SHARE 8

/* When processes have taken half of that, files give up some, so that there is something
 * left for the allocations of the kernel itself, which cannot wait for it. */
#define LOW_SHARE (2 * FREE_SHARE)

/* Files that are only in memory leave more: nothing can make room for the others. */
#define PINNED_SHARE 4

/* Write back when this part of the memory is dirty. */
#define DIRTY_SHARE     32
#define DIRTY_PAGES_MAX ((64ULL << 20) / PAGE_SIZE)

static struct list_head lru = LIST_HEAD_INIT(lru);
static struct pagecache_stats stats;

static u64 pages_for(u64 size)
{
    return (size >> PAGE_SHIFT) + ((size & (PAGE_SIZE - 1)) ? 1 : 0);
}

/* Whether the pages can be read again after they were dropped. */
static bool has_storage(const struct vfs_inode *in)
{
    return in->i_ops->read_pages;
}

void pagecache_init(struct vfs_inode *in)
{
    list_init(&in->pages.dirty);
    list_init(&in->pages.dirty_inodes);
}

void pagecache_get_stats(struct pagecache_stats *out)
{
    vfs_lock();
    *out = stats;
    vfs_unlock();
}

/* ------------------------------------------------------- single pages ------- */

static void mark_clean(struct cached_page *p)
{
    if (!(p->flags & CACHED_DIRTY))
        return;
    p->flags &= ~CACHED_DIRTY;
    list_del_init(&p->dirty);
    stats.dirty--;
    if (list_empty(&p->inode->pages.dirty))
        list_del_init(&p->inode->pages.dirty_inodes);
}

static void free_page(struct cached_page *p)
{
    struct vfs_inode *in = p->inode;

    mark_clean(p);
    list_del(&p->lru);
    radix_remove(&in->pages.pages, p->index);
    in->pages.count--;
    stats.pages--;
    if (!has_storage(in))
        stats.pinned--;
    page_put(p->page);
    kfree(p, sizeof(*p));
}

/* Drop up to `count` clean pages that nobody uses. What has to stay goes to the end of the
 * list, and is not looked at again soon. */
static size_t drop_unused(size_t count)
{
    size_t freed = 0;

    for (u64 left = stats.pages; left && freed < count && !list_empty(&lru); left--) {
        struct cached_page *p = list_entry(lru.next, struct cached_page, lru);

        /* Dropping a page that a process has too would free nothing. */
        if ((p->flags & CACHED_DIRTY) || page_is_shared(p->page)) {
            list_move(&p->lru, &lru);
            continue;
        }
        free_page(p);
        freed++;
    }
    return freed;
}

static void write_everything(void)
{
    struct vfs_super *sb;

    list_for_each_entry(sb, &vfs_supers, s_list)
        pagecache_write_super(sb);
}

/* What can be dropped counts as free. */
u64 pagecache_room(void)
{
    u64 free = pmm_free() + stats.pages - stats.pinned, keep = pmm_total() / PINNED_SHARE;

    return free > keep ? free - keep : 0;
}

/* Free some pages, if it has to be by writing the dirty ones. Returns how many. */
static size_t free_some(void)
{
    size_t freed = drop_unused(PAGECACHE_RUN);

    if (freed || !stats.dirty)
        return freed;
    write_everything();
    return drop_unused(PAGECACHE_RUN);
}

bool pagecache_make_free(bool now)
{
    size_t freed = 0;

    vfs_lock();
    if (now || pmm_free() < pmm_total() / LOW_SHARE)
        freed = free_some();
    if (now && !freed)
        freed = vfs_d_shrink();
    vfs_unlock();
    return freed;
}

/* Make room for one more page. */
static int make_room(const struct vfs_inode *in)
{
    if (!has_storage(in) && !pagecache_room())
        return -ENOSPC;
    if (pmm_free() <= pmm_total() / FREE_SHARE)
        free_some();
    return 0;
}

/* Hold the page with this number, with whatever it has in it. */
static int hold_page(struct vfs_inode *in, u64 index, struct cached_page **out)
{
    struct cached_page *p = radix_get(&in->pages.pages, index);
    int rc;

    if (p) {
        if (p->refs++ == 0)
            list_del_init(&p->lru);
        *out = p;
        return 0;
    }
    rc = make_room(in);
    if (rc < 0)
        return rc;
    p = kmalloc_zeroed(sizeof(*p));
    if (!p)
        return -ENOMEM;
    p->page = pmm_alloc_page(GFP_KERNEL);
    if (!p->page || radix_insert(&in->pages.pages, index, p) < 0) {
        if (p->page)
            page_put(p->page);
        kfree(p, sizeof(*p));
        return -ENOMEM;
    }
    p->data = phys_to_virt(page_to_phys(p->page));
    p->inode = in;
    p->index = index;
    p->refs = 1;
    list_init(&p->lru);
    list_init(&p->dirty);
    in->pages.count++;
    stats.pages++;
    if (!has_storage(in))
        stats.pinned++;
    *out = p;
    return 0;
}

void pagecache_put(struct cached_page *p)
{
    if (!p || --p->refs)
        return;
    if (!(p->flags & CACHED_VALID))
        free_page(p);
    else if (has_storage(p->inode))
        list_add_tail(&p->lru, &lru);
}

void pagecache_dirty(struct cached_page *p)
{
    struct page_cache *cache = &p->inode->pages;

    p->flags |= CACHED_VALID;
    if ((p->flags & CACHED_DIRTY) || !p->inode->i_ops->write_pages)
        return;
    p->flags |= CACHED_DIRTY;
    if (list_empty(&cache->dirty))
        list_add_tail(&cache->dirty_inodes, &p->inode->i_sb->s_dirty);
    list_add_tail(&p->dirty, &cache->dirty);
    stats.dirty++;
}

/* ------------------------------------------------------------- reading ------- */

/* Zero what a page has behind the end of the file. */
static void clear_tail(struct cached_page *p)
{
    u64 size = p->inode->size, start = p->index << PAGE_SHIFT;

    if (size <= start)
        memset(p->data, 0, PAGE_SIZE);
    else if (size - start < PAGE_SIZE)
        memset(p->data + (size - start), 0, PAGE_SIZE - (size_t)(size - start));
}

/* Get the contents of pages that follow each other. */
static int fill_pages(struct cached_page **pages, u32 count)
{
    struct vfs_inode *in = pages[0]->inode;
    int rc = 0;

    if (has_storage(in))
        rc = in->i_ops->read_pages(in, pages, count);
    for (u32 i = 0; rc == 0 && i < count; i++) {
        if (!has_storage(in))
            memset(pages[i]->data, 0, PAGE_SIZE);
        clear_tail(pages[i]);
        pages[i]->flags |= CACHED_VALID;
    }
    return rc;
}

int pagecache_get(struct vfs_inode *in, u64 index, struct cached_page **out)
{
    int rc = hold_page(in, index, out);

    if (rc < 0 || ((*out)->flags & CACHED_VALID))
        return rc;
    rc = fill_pages(out, 1);
    if (rc < 0) {
        pagecache_put(*out);
        *out = NULL;
    }
    return rc;
}

int pagecache_get_new(struct vfs_inode *in, u64 index, struct cached_page **out)
{
    return hold_page(in, index, out);
}

/* Read the pages of [index, end) that are missing, with few requests. Only a hint: an
 * error shows up in the pagecache_get() of the page. */
static void prefetch(struct vfs_inode *in, u64 index, u64 end)
{
    while (index < end) {
        struct cached_page *pages[PAGECACHE_RUN];
        u32 count = 0;
        int rc = 0;

        while (count < PAGECACHE_RUN && index + count < end &&
               !radix_get(&in->pages.pages, index + count)) {
            rc = hold_page(in, index + count, &pages[count]);
            if (rc < 0)
                break;
            count++;
        }
        if (count && fill_pages(pages, count) < 0)
            rc = -EIO;
        for (u32 i = 0; i < count; i++)
            pagecache_put(pages[i]);
        if (rc < 0)
            return;
        index += count ? count : 1;
    }
}

/* Get the pages [index, end) of a read, and some more if it goes on where the last one
 * ended. */
static void read_ahead(struct vfs_inode *in, u64 index, u64 end)
{
    struct page_cache *cache = &in->pages;
    u64 from = index, to = end;

    if (index == cache->read_next || index + 1 == cache->read_next) {
        to = ALIGN_DOWN(end, (u64)READ_AHEAD) + 2 * READ_AHEAD;
        from = MAX(index, cache->read_ahead);
        cache->read_ahead = MAX(to, cache->read_ahead);
    } else {
        cache->read_ahead = end;
    }
    cache->read_next = end;
    prefetch(in, from, MIN(to, pages_for(in->size)));
}

int pagecache_fault(struct vfs_inode *in, u64 index, struct cached_page **out)
{
    if (index >= pages_for(in->size))
        return -ENXIO;
    if (has_storage(in))
        read_ahead(in, index, index + 1);
    return pagecache_get(in, index, out);
}

ssize_t pagecache_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    size_t done = 0;

    if (off >= in->size || !len)
        return 0;
    len = (size_t)MIN((u64)len, in->size - off);
    if (has_storage(in))
        read_ahead(in, off >> PAGE_SHIFT, ((off + len - 1) >> PAGE_SHIFT) + 1);

    while (done < len) {
        u64 index = (off + done) >> PAGE_SHIFT;
        size_t within = (size_t)((off + done) & (PAGE_SIZE - 1));
        size_t n = MIN(len - done, PAGE_SIZE - within);
        struct cached_page *p;
        int rc;

        if (!has_storage(in) && !radix_get(&in->pages.pages, index)) {
            memset((u8 *)buf + done, 0, n);     /* a hole stays one */
            done += n;
            continue;
        }
        rc = pagecache_get(in, index, &p);
        if (rc < 0)
            return done ? (ssize_t)done : rc;
        memcpy((u8 *)buf + done, p->data + within, n);
        pagecache_put(p);
        done += n;
    }
    return (ssize_t)done;
}
EXPORT_SYMBOL(pagecache_read);

/* ------------------------------------------------------------ changing ------- */

int pagecache_make_writable(struct cached_page *p)
{
    const struct inode_ops *ops = p->inode->i_ops;
    int rc;

    if (p->flags & CACHED_WRITABLE)
        return 0;
    rc = ops->make_writable ? ops->make_writable(p->inode, p) : -EIO;
    if (rc < 0)
        return rc;
    /* The driver can have written it already, in the middle of this. */
    pagecache_dirty(p);
    if (p->flags & CACHED_DIRTY)
        p->flags |= CACHED_WRITABLE;
    return 0;
}

/* From now on, a write to one of these pages asks again. */
static void write_protect(struct cached_page **pages, u32 count)
{
    bool needed = false;

    for (u32 i = 0; i < count; i++) {
        needed |= pages[i]->flags & CACHED_WRITABLE;
        pages[i]->flags &= ~CACHED_WRITABLE;
    }
    if (needed)
        filemap_write_protect(pages[0]->inode, pages[0]->index, pages[0]->index + count);
}

/* The file gets longer. A mapping can have left something in the page with its end, and the
 * new part of that page may need a place on the disk. */
static void grow(struct vfs_inode *in, u64 size)
{
    struct cached_page *p = radix_get(&in->pages.pages, in->size >> PAGE_SHIFT);

    if (p && (p->flags & CACHED_VALID)) {
        write_protect(&p, 1);
        clear_tail(p);
    }
    in->size = size;
}

void pagecache_copy_in(struct vfs_inode *in, struct cached_page **pages, u64 off,
                       const void *buf, size_t len)
{
    size_t done = 0;

    if (off + len > in->size)
        grow(in, off + len);
    for (u32 i = 0; done < len; i++) {
        size_t within = (size_t)((off + done) & (PAGE_SIZE - 1));
        size_t n = MIN(len - done, PAGE_SIZE - within);

        memcpy(pages[i]->data + within, (const u8 *)buf + done, n);
        pagecache_dirty(pages[i]);
        done += n;
    }
}

void pagecache_update(struct vfs_inode *in, u64 off, const void *buf, size_t len)
{
    size_t done = 0;

    if (len && off + len > in->size)
        grow(in, off + len);
    while (done < len) {
        struct cached_page *p = radix_get(&in->pages.pages, (off + done) >> PAGE_SHIFT);
        size_t within = (size_t)((off + done) & (PAGE_SIZE - 1));
        size_t n = MIN(len - done, PAGE_SIZE - within);

        if (p && (p->flags & CACHED_VALID))
            memcpy(p->data + within, (const u8 *)buf + done, n);
        done += n;
    }
}
EXPORT_SYMBOL(pagecache_update);

static int zero_part(struct vfs_inode *in, u64 off, size_t len)
{
    struct cached_page *p;
    int rc;

    /* If nothing is written back, only a page that is there matters. */
    if (!len || (!in->i_ops->write_pages && !radix_get(&in->pages.pages, off >> PAGE_SHIFT)))
        return 0;
    rc = pagecache_get(in, off >> PAGE_SHIFT, &p);
    if (rc < 0)
        return rc;
    memset(p->data + (off & (PAGE_SIZE - 1)), 0, len);
    pagecache_dirty(p);
    pagecache_put(p);
    return 0;
}

/* Forget the pages [index, end), for processes that have mapped them too. */
static void drop_range(struct vfs_inode *in, u64 index, u64 end)
{
    struct cached_page *p;

    for (u64 i = index; (p = radix_next(&in->pages.pages, &i)) && i < end; i++) {
        if (page_is_shared(p->page)) {
            filemap_unmap(in, i, end);
            break;
        }
    }
    for (; (p = radix_next(&in->pages.pages, &index)) && index < end; index++) {
        if (p->refs)
            p->flags &= ~CACHED_VALID;
        else
            free_page(p);
    }
}

int pagecache_zero(struct vfs_inode *in, u64 from, u64 to)
{
    u64 first = pages_for(from), last = to >> PAGE_SHIFT;       /* whole pages */
    u64 head_end = MIN(first << PAGE_SHIFT, to);
    int rc;

    if (from >= to)
        return 0;
    rc = zero_part(in, from, (size_t)(head_end - from));
    if (rc == 0 && last >= first)
        rc = zero_part(in, last << PAGE_SHIFT, (size_t)(to - (last << PAGE_SHIFT)));
    if (rc == 0)
        drop_range(in, first, last);
    return rc;
}
EXPORT_SYMBOL(pagecache_zero);

int pagecache_resize(struct vfs_inode *in, u64 size)
{
    size_t tail = (size_t)(size & (PAGE_SIZE - 1));
    int rc;

    if (size >= in->size) {
        grow(in, size);
        return 0;
    }
    /* Growing the file again must not bring the old bytes back. */
    rc = zero_part(in, size, tail ? PAGE_SIZE - tail : 0);
    if (rc < 0)
        return rc;
    in->size = size;
    drop_range(in, pages_for(size), ~0ULL);
    return 0;
}
EXPORT_SYMBOL(pagecache_resize);

void pagecache_drop(struct vfs_inode *in)
{
    drop_range(in, 0, ~0ULL);
}

void pagecache_forget(struct vfs_inode *in)
{
    struct cached_page *p;

    for (u64 i = 0; (p = radix_next(&in->pages.pages, &i)); i++)
        if (!p->refs && !(p->flags & CACHED_DIRTY) && !page_is_shared(p->page))
            free_page(p);
}

/* -------------------------------------------------------- writing back ------- */

static bool index_before(const struct list_head *a, const struct list_head *b)
{
    return list_entry(a, struct cached_page, dirty)->index <
           list_entry(b, struct cached_page, dirty)->index;
}

int pagecache_write(struct vfs_inode *in)
{
    struct list_head *dirty = &in->pages.dirty;

    list_sort(dirty, index_before);
    while (!list_empty(dirty)) {
        struct cached_page *pages[PAGECACHE_RUN];
        struct list_head *next = dirty->next;
        u32 count = 0;
        int rc;

        while (count < PAGECACHE_RUN && next != dirty) {
            struct cached_page *p = list_entry(next, struct cached_page, dirty);

            if (count && p->index != pages[0]->index + count)
                break;
            pages[count++] = p;
            next = next->next;
        }
        write_protect(pages, count);
        for (u32 i = 0; i < count; i++)
            clear_tail(pages[i]);
        rc = in->i_ops->write_pages(in, pages, count);
        if (rc < 0)
            return rc;
        for (u32 i = 0; i < count; i++)
            mark_clean(pages[i]);
    }
    return 0;
}
EXPORT_SYMBOL(pagecache_write);

int pagecache_write_super(struct vfs_super *sb)
{
    while (!list_empty(&sb->s_dirty)) {
        struct page_cache *cache = list_entry(sb->s_dirty.next, struct page_cache,
                                              dirty_inodes);
        int rc = pagecache_write(list_entry(cache, struct vfs_inode, pages));

        if (rc < 0)
            return rc;
    }
    return 0;
}
EXPORT_SYMBOL(pagecache_write_super);

void pagecache_balance(void)
{
    if (stats.dirty > MIN((u64)pmm_total() / DIRTY_SHARE, DIRTY_PAGES_MAX))
        write_everything();
}
