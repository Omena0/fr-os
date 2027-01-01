/*
 * file.c - the contents of files.
 *
 * Data is in the page cache, and gets to the disk with the next commit at the latest,
 * before the metadata that says where it is. So after a crash a file never has
 * blocks with what was in them before.
 */
#include <klog.h>
#include <pagecache.h>
#include <pmm.h>
#include <uapi/syscall.h>
#include "ext4.h"

/* The most that one operation writes or reserves. */
#define WRITE_PAGES    64u
#define RESERVE_BLOCKS 2048u

static u64 max_size(const struct ext4_volume *vol)
{
    return (u64)EXT4_MAX_FILE_BLOCKS << vol->block_bits;
}

static u32 blocks_for(const struct ext4_volume *vol, u64 size)
{
    return (u32)((size + vol->block_size - 1) >> vol->block_bits);
}

/* ---------------------------------------------------- pages and the disk -- */

/* Where block `i` of some pages that follow each other is in memory. */
static u8 *block_data(const struct ext4_volume *vol, struct cached_page **pages, u32 i)
{
    u32 per_page = PAGE_SIZE / vol->block_size;

    return pages[i / per_page]->data + (size_t)(i % per_page) * vol->block_size;
}

/* Read or write pages that follow each other, in requests that are as large as the blocks
 * on the disk allow. */
static int move_pages(struct vfs_inode *in, struct cached_page **pages, u32 count,
                      bool write)
{
    struct ext4_volume *vol = ext4_vol(in);
    u32 per_page = PAGE_SIZE / vol->block_size, blocks = count * per_page;
    u8 *staging = vol->cache.staging;
    struct ext4_map map;

    for (u32 i = 0; i < blocks; i += map.count) {
        int rc = ext4_map(in, (u32)(pages[0]->index * per_page) + i, &map);
        u64 sector;

        if (rc < 0)
            return rc;
        map.count = MIN(MIN(map.count, blocks - i), BUFFER_STAGING_BYTES / vol->block_size);
        if (!map.block || map.unwritten) {
            for (u32 k = 0; !write && k < map.count; k++)
                memset(block_data(vol, pages, i + k), 0, vol->block_size);
            continue;
        }
        if (map.block >= vol->blocks || map.count > vol->blocks - map.block)
            return ext4_fail(vol, -EIO, "a file has a block that does not exist,",
                             map.block);
        sector = map.block * vol->cache.sectors;
        for (u32 k = 0; write && k < map.count; k++)
            memcpy(staging + (size_t)k * vol->block_size, block_data(vol, pages, i + k),
                   vol->block_size);
        rc = write ? block_write(vol->dev, sector, map.count * vol->cache.sectors, staging)
                   : block_read(vol->dev, sector, map.count * vol->cache.sectors, staging);
        if (rc < 0) {
            klog_emit(KLOG_ERROR, "ext4", "%s: could not %s %u blocks at %llu: %d",
                      vol->dev->name, write ? "write" : "read", map.count,
                      (unsigned long long)map.block, rc);
            return -EIO;
        }
        for (u32 k = 0; !write && k < map.count; k++)
            memcpy(block_data(vol, pages, i + k), staging + (size_t)k * vol->block_size,
                   vol->block_size);
    }
    return 0;
}

int ext4_read_pages(struct vfs_inode *in, struct cached_page **pages, u32 count)
{
    return move_pages(in, pages, count, false);
}

int ext4_write_pages(struct vfs_inode *in, struct cached_page **pages, u32 count)
{
    return ext4_vol(in)->failed ? -EROFS : move_pages(in, pages, count, true);
}

/* ---------------------------------------------------------------- writing -- */

/* A good place for file block `index`: right behind the one before it. */
static u64 write_goal(struct vfs_inode *in, u32 index)
{
    struct ext4_map map;

    if (!index || ext4_map(in, index - 1, &map) < 0 || !map.block)
        return 0;
    return map.block + 1;
}

/* Fill a hole at `index`, of at most `count` blocks. */
static int fill_hole(struct vfs_inode *in, u32 index, u32 count, bool unwritten,
                     struct ext4_map *map)
{
    u32 got;
    int rc = ext4_alloc_blocks(in, write_goal(in, index), count, false, &map->block,
                               &got);

    if (rc < 0)
        return rc;
    rc = ext4_extent_add(in, index, map->block, got, unwritten);
    if (rc < 0) {
        ext4_free_blocks(in, map->block, got, false);
        return rc;
    }
    map->count = got;
    map->unwritten = unwritten;
    return 0;
}

/* Find blocks for a write, or take some that are free. They follow each other, so it can
 * be less than all of it. Returns the number of bytes, from `off` on, that have them. */
static ssize_t write_blocks(struct vfs_inode *in, u64 off, size_t len)
{
    struct ext4_volume *vol = ext4_vol(in);
    u32 index = (u32)(off >> vol->block_bits);
    u32 count = (u32)((off + len - 1) >> vol->block_bits) - index + 1;
    struct ext4_map map;
    int rc = ext4_map(in, index, &map);

    if (rc < 0)
        return rc;
    count = MIN(count, map.count);
    if (!map.block) {
        rc = fill_hole(in, index, count, false, &map);
        count = map.count;
    } else if (map.unwritten) {
        rc = ext4_extent_mark(in, index, map.block, count, false);
    }
    if (rc < 0)
        return rc;
    return (ssize_t)MIN((u64)len, ((u64)(index + count) << vol->block_bits) - off);
}

/* Hold the pages of a write. They come before the blocks: the rest of a page that is
 * written in part has to be there while it is still known where it is. */
static int hold_pages(struct vfs_inode *in, u64 off, size_t len, struct cached_page **pages,
                      u32 count)
{
    bool page_blocks = ext4_vol(in)->block_size == PAGE_SIZE;

    for (u32 i = 0; i < count; i++) {
        u64 index = (off >> PAGE_SHIFT) + i, start = index << PAGE_SHIFT;
        bool whole = page_blocks && off <= start && off + len >= start + PAGE_SIZE;
        int rc = whole ? pagecache_get_new(in, index, &pages[i])
                       : pagecache_get(in, index, &pages[i]);

        if (rc < 0) {
            pages[i] = NULL;
            return rc;
        }
    }
    return 0;
}

/* One operation. Returns how much it has written. */
static ssize_t write_run(struct vfs_inode *in, u64 off, const void *buf, size_t len,
                         struct cached_page **pages)
{
    struct ext4_volume *vol = ext4_vol(in);
    int rc = ext4_begin(vol);
    ssize_t n;

    if (rc < 0)
        return rc;
    n = write_blocks(in, off, len);
    if (n > 0) {
        pagecache_copy_in(in, pages, off, buf, (size_t)n);
        vfs_touch(in);
    }
    rc = ext4_end(vol, ext4_store(in));
    return rc < 0 ? rc : n;
}

/* As write_run(), but what will be written is not known yet. */
int ext4_make_writable(struct vfs_inode *in, struct cached_page *page)
{
    struct ext4_volume *vol = ext4_vol(in);
    u64 off = page->index << PAGE_SHIFT, end = MIN(in->size, off + PAGE_SIZE);
    int rc = ext4_begin(vol), stored;

    if (rc < 0)
        return rc;
    while (rc == 0 && off < end) {
        ssize_t n = write_blocks(in, off, (size_t)(end - off));

        if (n < 0)
            rc = (int)n;
        else
            off += (u64)n;
    }
    if (rc == 0) {
        pagecache_dirty(page);
        vfs_touch(in);
    }
    stored = ext4_store(in);
    return ext4_end(vol, rc < 0 ? rc : stored);
}

ssize_t ext4_write_data(struct vfs_inode *in, u64 off, const void *buf, size_t len)
{
    struct ext4_volume *vol = ext4_vol(in);
    size_t done = 0;

    if (!len)
        return 0;
    if (off >= max_size(vol))
        return -EFBIG;
    len = (size_t)MIN((u64)len, max_size(vol) - off);

    while (done < len) {
        struct cached_page *pages[WRITE_PAGES] = { NULL };
        size_t within = (size_t)((off + done) & (PAGE_SIZE - 1));
        size_t part = MIN(len - done, WRITE_PAGES * PAGE_SIZE - within);
        u32 count = (u32)((within + part + PAGE_SIZE - 1) / PAGE_SIZE);
        ssize_t n = hold_pages(in, off + done, part, pages, count);

        if (n == 0)
            n = write_run(in, off + done, (const u8 *)buf + done, part, pages);
        for (u32 i = 0; i < count; i++)
            pagecache_put(pages[i]);
        if (n <= 0)
            return done ? (ssize_t)done : n;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

ssize_t ext4_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    return pagecache_read(in, off, buf, len);
}

ssize_t ext4_write(struct vfs_inode *in, u64 off, const void *buf, size_t len)
{
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    return ext4_write_data(in, off, buf, len);
}

/* ---------------------------------------------------- truncate, fallocate -- */

static int free_range(struct vfs_inode *in, u32 from, u32 end)
{
    struct ext4_volume *vol = ext4_vol(in);

    while (from < end) {
        int rc = ext4_begin(vol);

        if (rc < 0)
            return rc;
        rc = ext4_end(vol, ext4_extent_remove(in, from, end, &from));
        if (rc < 0)
            return rc;
    }
    return 0;
}

int ext4_free_from(struct vfs_inode *in, u32 first)
{
    return free_range(in, first, EXT4_MAX_FILE_BLOCKS);
}

int ext4_truncate(struct vfs_inode *in, u64 size)
{
    struct ext4_volume *vol = ext4_vol(in);
    bool shrink = size <= in->size;
    int rc;

    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    if (size > max_size(vol))
        return -EFBIG;
    rc = ext4_begin(vol);
    if (rc < 0)
        return rc;
    rc = pagecache_resize(in, size);
    if (rc == 0) {
        vfs_touch(in);
        rc = shrink ? ext4_orphan_add(in) : 0;
        if (rc == 0)
            rc = ext4_store(in);
    }
    rc = ext4_end(vol, rc);
    if (rc < 0 || !shrink)
        return rc;

    rc = ext4_free_from(in, blocks_for(vol, size));
    /* Without a name it has to stay on the list. */
    if (rc < 0 || !in->nlink)
        return rc;
    rc = ext4_begin(vol);
    return rc < 0 ? rc : ext4_end(vol, ext4_orphan_remove(in));
}

/* Make whole blocks read as zeroes and keep them, as one operation. Returns how many
 * it took care of. */
static int reserve_run(struct vfs_inode *in, u32 index, u32 count, bool zero, u32 *did)
{
    struct ext4_map map;
    int rc = ext4_map(in, index, &map);

    if (rc < 0)
        return rc;
    *did = count = MIN(MIN(count, map.count), RESERVE_BLOCKS);
    if (!map.block) {
        rc = fill_hole(in, index, count, true, &map);
        *did = map.count;
        return rc;
    }
    if (!zero || map.unwritten)
        return 0;
    return ext4_extent_mark(in, index, map.block, count, true);
}

static int reserve_range(struct vfs_inode *in, u32 from, u32 end, bool zero)
{
    struct ext4_volume *vol = ext4_vol(in);

    while (from < end) {
        u32 did = 0;
        int rc = ext4_begin(vol);

        if (rc < 0)
            return rc;
        rc = reserve_run(in, from, end - from, zero, &did);
        if (rc == 0)
            rc = ext4_store(in);
        rc = ext4_end(vol, rc);
        if (rc < 0)
            return rc;
        from += did;
    }
    return 0;
}

int ext4_fallocate(struct vfs_inode *in, u32 mode, u64 off, u64 len)
{
    struct ext4_volume *vol = ext4_vol(in);
    bool punch = mode & FALLOC_FL_PUNCH_HOLE;
    bool zero = mode & FALLOC_FL_ZERO_RANGE;
    u64 end = off + len;
    u32 first, last;            /* the whole blocks in the range */
    int rc = 0, rc2;

    if (end > max_size(vol)) {
        if (!punch)
            return -EFBIG;
        end = max_size(vol);
        if (off >= end)
            return 0;
    }
    first = blocks_for(vol, off);
    last = (u32)(end >> vol->block_bits);

    if (punch || zero)
        rc = pagecache_zero(in, off, MIN(end, in->size));
    if (rc == 0 && punch && first < last)
        rc = free_range(in, first, last);
    if (rc == 0 && zero && first < last)
        rc = reserve_range(in, first, last, true);
    if (rc == 0 && !punch)
        rc = reserve_range(in, (u32)(off >> vol->block_bits), blocks_for(vol, end), false);

    /* What was reserved before the volume was full stays reserved. */
    rc2 = ext4_begin(vol);
    if (rc2 < 0)
        return rc < 0 ? rc : rc2;
    if (rc == 0 && !(mode & FALLOC_FL_KEEP_SIZE) && end > in->size)
        pagecache_resize(in, end);
    vfs_touch(in);
    rc2 = ext4_end(vol, ext4_store(in));
    return rc < 0 ? rc : rc2;
}

int ext4_fsync(struct vfs_inode *in)
{
    if (in->i_sb->s_flags & VFS_RDONLY)
        return ext4_vol(in)->failed ? -EIO : 0;
    return ext4_commit(ext4_vol(in));
}
