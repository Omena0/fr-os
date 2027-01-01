/*
 * file.c - the contents of files.
 *
 * Data goes to the buffer cache, and to the disk with the next commit at the latest,
 * before the metadata that says where it is. So after a crash a file never has
 * blocks with what was in them before.
 */
#include <klog.h>
#include <uapi/syscall.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* The most blocks one operation writes or reserves. */
#define WRITE_BLOCKS   256u
#define RESERVE_BLOCKS 2048u

/* A program that reads from start to end gets the blocks in pieces of this size,
 * and at least one piece ahead. */
#define READ_AHEAD     32u

static u64 max_size(const struct ext4_volume *vol)
{
    return (u64)EXT4_MAX_FILE_BLOCKS << vol->block_bits;
}

static u32 blocks_for(const struct ext4_volume *vol, u64 size)
{
    return (u32)((size + vol->block_size - 1) >> vol->block_bits);
}

/* ---------------------------------------------------------------- reading -- */

/* Get the blocks [index, end) of a read, and some more if it goes on where the last
 * one ended. */
static void read_prefetch(struct vfs_inode *in, u32 index, u32 end)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    u32 count;

    if (index == ei->read_next || index + 1 == ei->read_next) {
        end = ALIGN_DOWN(end, READ_AHEAD) + 2 * READ_AHEAD;
        index = MAX(index, ei->read_ahead);
        ei->read_ahead = MAX(end, ei->read_ahead);
    } else {
        ei->read_ahead = end;
    }
    end = MIN(end, blocks_for(vol, in->size));
    count = end > index ? end - index : 0;
    while (count) {
        struct ext4_map map;
        u32 n;

        if (ext4_map(in, index, &map) < 0)
            return;
        n = MIN(map.count, count);
        if (map.block && !map.unwritten)
            buffer_prefetch(&vol->cache, map.block, n);
        index += n;
        count -= n;
    }
}

ssize_t ext4_read_data(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_map map = { 0 };
    size_t done = 0;
    u32 first, last;

    if (off >= in->size || !len)
        return 0;
    len = (size_t)MIN((u64)len, in->size - off);
    first = (u32)(off >> vol->block_bits);
    last = (u32)((off + len - 1) >> vol->block_bits);
    read_prefetch(in, first, last + 1);
    ext4_i(in)->read_next = last + 1;

    while (done < len) {
        u64 pos = off + done;
        size_t within = (size_t)(pos & (vol->block_size - 1));
        size_t n = MIN(len - done, (size_t)vol->block_size - within);
        int rc = 0;

        if (!map.count)
            rc = ext4_map(in, (u32)(pos >> vol->block_bits), &map);
        if (rc == 0 && map.block && !map.unwritten) {
            struct buffer *b;

            rc = buffer_read(&vol->cache, map.block, &b);
            if (rc == 0) {
                memcpy((u8 *)buf + done, b->data + within, n);
                buffer_release(&vol->cache, b);
            }
        } else if (rc == 0) {
            memset((u8 *)buf + done, 0, n);
        }
        if (rc < 0)
            return done ? (ssize_t)done : rc;
        if (map.block)
            map.block++;
        map.count--;
        done += n;
    }
    return (ssize_t)done;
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
        ext4_free_blocks(in, map->block, got, BUFFER_DATA);
        return rc;
    }
    map->count = got;
    map->unwritten = unwritten;
    return 0;
}

/* Write into blocks that lie next to each other, as one operation. */
static ssize_t write_run(struct vfs_inode *in, u64 off, const u8 *buf, size_t len)
{
    struct ext4_volume *vol = ext4_vol(in);
    u32 index = (u32)(off >> vol->block_bits);
    size_t done = 0;
    struct ext4_map map;
    bool fresh;
    u32 count;
    int rc;

    len = (size_t)MIN((u64)len, ((u64)(index + WRITE_BLOCKS) << vol->block_bits) - off);
    count = (u32)((off + len - 1) >> vol->block_bits) - index + 1;

    rc = ext4_map(in, index, &map);
    if (rc < 0)
        return rc;
    fresh = !map.block || map.unwritten;        /* there is nothing in them */
    count = MIN(count, map.count);
    if (!map.block) {
        rc = fill_hole(in, index, count, false, &map);
        if (rc < 0)
            return rc;
        count = map.count;
    } else if (map.unwritten) {
        rc = ext4_extent_mark(in, index, map.block, count, false);
        if (rc < 0)
            return rc;
    }

    for (u32 i = 0; i < count; i++) {
        size_t within = (size_t)((off + done) & (vol->block_size - 1));
        size_t n = MIN(len - done, (size_t)vol->block_size - within);
        struct buffer *b;

        rc = fresh || n == vol->block_size
                 ? buffer_new(&vol->cache, map.block + i, &b)
                 : buffer_read(&vol->cache, map.block + i, &b);
        if (rc < 0) {
            /* These blocks are mapped already, and have something old in them. */
            if (fresh)
                return ext4_fail(vol, rc, "could not write block", map.block + i);
            return done ? (ssize_t)done : rc;
        }
        memcpy(b->data + within, buf + done, n);
        buffer_dirty(&vol->cache, b, BUFFER_DATA);
        buffer_release(&vol->cache, b);
        done += n;
    }
    return (ssize_t)done;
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
        int rc = ext4_begin(vol);
        ssize_t n;

        if (rc < 0)
            return done ? (ssize_t)done : rc;
        n = write_run(in, off + done, (const u8 *)buf + done, len - done);
        if (n > 0) {
            done += (size_t)n;
            if (off + done > in->size)
                in->size = off + done;
            vfs_touch(in);
        }
        rc = ext4_store(in);
        rc = ext4_end(vol, rc);
        if (rc < 0)
            return rc;
        if (n <= 0)
            return done ? (ssize_t)done : n;
    }
    return (ssize_t)done;
}

ssize_t ext4_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    return ext4_read_data(in, off, buf, len);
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

/* Zero a part of one block. Where nothing was written there is nothing to do. */
static int zero_part(struct vfs_inode *in, u64 off, size_t len)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_map map;
    struct buffer *b;
    int rc;

    if (!len)
        return 0;
    rc = ext4_map(in, (u32)(off >> vol->block_bits), &map);
    if (rc < 0 || !map.block || map.unwritten)
        return rc;
    rc = buffer_read(&vol->cache, map.block, &b);
    if (rc < 0)
        return rc;
    memset(b->data + (off & (vol->block_size - 1)), 0, len);
    buffer_dirty(&vol->cache, b, BUFFER_DATA);
    buffer_release(&vol->cache, b);
    return 0;
}

int ext4_truncate(struct vfs_inode *in, u64 size)
{
    struct ext4_volume *vol = ext4_vol(in);
    u32 tail = (u32)(size & (vol->block_size - 1));
    bool shrink = size <= in->size;
    int rc;

    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    if (size > max_size(vol))
        return -EFBIG;
    rc = ext4_begin(vol);
    if (rc < 0)
        return rc;
    /* Growing the file again must not bring the old bytes back. */
    if (shrink && tail)
        rc = zero_part(in, size, vol->block_size - tail);
    if (rc == 0) {
        in->size = size;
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
    struct ext4_volume *vol = ext4_vol(in);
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
    rc = ext4_extent_mark(in, index, map.block, count, true);
    if (rc == 0)
        buffer_forget(&vol->cache, map.block, count, BUFFER_DATA);
    return rc;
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

    if (punch || zero) {
        u64 head_end = MIN((u64)first << vol->block_bits, end);
        u64 tail = (u64)last << vol->block_bits;

        rc = zero_part(in, off, (size_t)(head_end - off));
        if (rc == 0 && last >= first)
            rc = zero_part(in, tail, (size_t)(end - tail));
    }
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
        in->size = end;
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
