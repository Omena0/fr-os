/*
 * frfs.c - the FrFS on-disk filesystem.
 *
 * Layout (tools/mkfs.py writes it):
 *   block 0            superblock
 *   block 1            inode bitmap
 *   block 2            block bitmap
 *   block 3..          inode table, 128 bytes per inode
 *   data_block_start.. data blocks, 12 direct per inode plus one single
 *                      indirect block
 *
 * This file is both the volume scanner (fs_mount_root, which identifies a
 * device carrying an FrFS superblock) and the VFS driver (vfs_init_frfs +
 * frfs_mount), which publishes the same tree as vfs_inodes. The mount is
 * read-only: the inode op table has no create/mkdir/write, so write(2) and
 * open-for-write return EROFS. The VFS layer (vfs.h) is what the syscalls talk
 * to; this driver is how FrFS fills it in. An ext4 driver or a page cache
 * plugs into the same interface and none of them has to know this layout.
 */
#include <block.h>
#include <fs.h>
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <sched.h>
#include <process.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

#define FRFS_MAGIC 0x53465246u

#define FRFS_ALIGN_UP(n, m) (((n) + (m) - 1) & ~((m) - 1))

struct frfs_superblock {
    u32 magic;
    u32 version;
    u32 block_size;
    u32 total_blocks;
    u32 inode_count;
    u32 inode_size;
    u32 inode_table_block;
    u32 inode_bitmap_block;
    u32 block_bitmap_block;
    u32 data_block_start;
    u32 root_inode;
    u32 flags;
    u64 created;
} __attribute__((packed));

struct frfs_disk_inode {
    u16 mode;
    u16 nlink;
    u32 uid;
    u32 gid;
    u64 size;
    u64 blocks;
    u32 mtime;
    u32 flags;
    u32 direct[12];
    u32 indirect;
    u32 reserved[10];
} __attribute__((packed));

struct frfs_dirent {
    u32 ino;
    u16 rec_len;
    u8 name_len;
    u8 type;
    char name[];
} __attribute__((packed));

static struct fs_super frfs;
static bool frfs_mounted;

static int frfs_write_block(u32 block, const void *buf)
{
    if (!frfs.dev || block >= frfs.total_blocks)
        return -EIO;
    return block_write(frfs.dev,
                       (u64)block * (frfs.block_size / BLOCK_SECTOR_SIZE),
                       frfs.block_size / BLOCK_SECTOR_SIZE, buf) < 0 ? -EIO : 0;
}

static int frfs_read_block(u32 block, void *buf)
{
    if (!frfs.dev || block >= frfs.total_blocks)
        return -EIO;
    return block_read(frfs.dev,
                      (u64)block * (frfs.block_size / BLOCK_SECTOR_SIZE),
                      frfs.block_size / BLOCK_SECTOR_SIZE, buf) < 0 ? -EIO : 0;
}

/* Serialise an inode back to the on-disk inode table (mkfs layout: 128-byte
 * records, 12 direct + one indirect block pointer). */
static int frfs_write_inode(u32 ino, const struct fs_inode *in)
{
    u8 block[4096];
    u64 byte_off;
    u32 blk;
    size_t within;
    struct frfs_disk_inode di;
    int r;

    if (!frfs_mounted)
        return -EIO;
    if (ino == 0 || ino > frfs.inode_count)
        return -EINVAL;

    byte_off = (u64)(ino - 1) * frfs.inode_size;
    blk = frfs.inode_table_block + (u32)(byte_off / frfs.block_size);
    within = (size_t)(byte_off % frfs.block_size);
    if (within + sizeof(di) > frfs.block_size)
        return -EIO;

    r = frfs_read_block(blk, block);
    if (r < 0)
        return r;

    di.mode = in->mode;
    di.nlink = in->nlink;
    di.uid = 0;
    di.gid = 0;
    di.size = in->size;
    di.blocks = in->blocks;
    di.mtime = 0;
    di.flags = 0;
    memcpy(di.direct, in->direct, sizeof(di.direct));
    di.indirect = in->indirect;
    memset(di.reserved, 0, sizeof(di.reserved));

    memcpy(block + within, &di, sizeof(di));
    return frfs_write_block(blk, block);
}

/* ---- allocation bitmaps ---- */

enum frfs_bitmap {
    FRFS_BM_INODE,
    FRFS_BM_BLOCK,
};

static int frfs_bitmap_block(enum frfs_bitmap which)
{
    return which == FRFS_BM_INODE ? frfs.inode_bitmap_block
                                  : frfs.block_bitmap_block;
}

static u32 frfs_bitmap_max(enum frfs_bitmap which)
{
    /* Inodes are 1..inode_count-1 (0 never used); blocks are 0..total-1. */
    return which == FRFS_BM_INODE ? frfs.inode_count : frfs.total_blocks;
}

/* Find a free entry in `which` bitmap and mark it used. `start` is the first
 * index to consider (0 for inodes, data_block_start for blocks). */
static int frfs_alloc_from_bitmap(enum frfs_bitmap which, u32 start, u32 *out)
{
    u8 bm[4096];
    u32 max = frfs_bitmap_max(which);
    u32 bblk = frfs_bitmap_block(which);
    int r;

    if (start >= max)
        return -ENOSPC;
    r = frfs_read_block(bblk, bm);
    if (r < 0)
        return r;
    for (u32 i = start; i < max; i++) {
        if (!(bm[i / 8] & (1u << (i % 8)))) {
            bm[i / 8] |= (u8)(1u << (i % 8));
            r = frfs_write_block(bblk, bm);
            if (r < 0)
                return r;
            *out = i;
            return 0;
        }
    }
    return -ENOSPC;
}

static int frfs_clear_bitmap(enum frfs_bitmap which, u32 idx)
{
    u8 bm[4096];
    u32 bblk = frfs_bitmap_block(which);
    int r;

    r = frfs_read_block(bblk, bm);
    if (r < 0)
        return r;
    bm[idx / 8] &= (u8)~(1u << (idx % 8));
    return frfs_write_block(bblk, bm);
}

/* Set data block `index` of `in` to `blk`. If index >= 12 the single indirect
 * block is allocated on first use. Handles the on-disk fs_inode only; caller
 * picks up `blk` and persists the inode itself. */
static int frfs_set_data_block(struct fs_inode *in, u32 index, u32 blk)
{
    u8 scratch[4096];
    u32 *ptrs;
    int r;

    if (index < 12) {
        in->direct[index] = blk;
        return 0;
    }
    index -= 12;
    if (index >= 4096 / sizeof(u32))
        return -EFBIG;

    if (!in->indirect) {
        u32 ib;

        r = frfs_alloc_from_bitmap(FRFS_BM_BLOCK, frfs.data_block_start, &ib);
        if (r < 0)
            return r;
        memset(scratch, 0, sizeof(scratch));
        r = frfs_write_block(ib, scratch);
        if (r < 0) {
            frfs_clear_bitmap(FRFS_BM_BLOCK, ib);
            return r;
        }
        in->indirect = ib;
    }
    r = frfs_read_block(in->indirect, scratch);
    if (r < 0)
        return r;
    ptrs = (u32 *)scratch;
    ptrs[index] = blk;
    return frfs_write_block(in->indirect, scratch);
}

static u32 frfs_nblocks_for(const struct fs_inode *in)
{
    /* mkfs counts data blocks plus (if present) the indirect block, each in
     * 512-byte units (4096/512 = 8 per FrFS block). */
    u32 nb = 0;

    for (u32 i = 0; i < 12; i++)
        if (in->direct[i])
            nb++;
    if (in->indirect) {
        nb += 1;   /* the indirect block itself, already scaled below */
        /* count the indirect pointers actually in use */
        u8 scratch[4096];
        u32 *ptrs;

        if (frfs_read_block(in->indirect, scratch) == 0) {
            ptrs = (u32 *)scratch;
            for (u32 i = 0; i < 4096 / sizeof(u32); i++)
                if (ptrs[i])
                    nb++;
        }
    }
    return nb * (frfs.block_size / 512);
}

static u32 inode_block_at(const struct fs_inode *in, u32 index, u8 *scratch)
{
    u32 *ptrs;

    if (index < 12)
        return in->direct[index];

    if (!in->indirect)
        return 0;
    if (frfs_read_block(in->indirect, scratch) < 0)
        return 0;

    ptrs = (u32 *)scratch;
    index -= 12;
    if (index >= 4096 / sizeof(u32))
        return 0;
    return ptrs[index];
}

/* Write `len` bytes of `buf` at `off` in the on-disk inode, allocating data
 * blocks (direct, then the single indirect block) as needed, and persist the
 * inode. The in-memory `in` is updated (size/blocks/direct/indirect) so the
 * caller's copy stays authoritative. Returns bytes written or -errno. */static ssize_t fs_write_inode_data(struct fs_inode *in, u64 off,
                                   const void *buf, size_t len)
{
    u8 block[4096];
    size_t done = 0;

    if (!in || !(in->mode & FS_IFREG))
        return -EISDIR;

    while (done < len) {
        u64 pos = off + done;
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        size_t n = frfs.block_size - within;
        u32 b;
        int r;

        if (n > len - done)
            n = len - done;

        b = inode_block_at(in, index, block);
        if (b == 0) {
            u32 blk;

            r = frfs_alloc_from_bitmap(FRFS_BM_BLOCK, frfs.data_block_start,
                                       &blk);
            if (r < 0)
                return done ? (ssize_t)done : r;
            memset(block, 0, sizeof(block));
            r = frfs_set_data_block(in, index, blk);
            if (r < 0) {
                frfs_clear_bitmap(FRFS_BM_BLOCK, blk);
                return done ? (ssize_t)done : r;
            }
            b = blk;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return done ? (ssize_t)done : r;
        memcpy(block + within, (const u8 *)buf + done, n);
        r = frfs_write_block(b, block);
        if (r < 0)
            return done ? (ssize_t)done : r;
        done += n;
    }
    if (len && off + len > in->size)
        in->size = off + len;
    in->blocks = frfs_nblocks_for(in);
    frfs_write_inode(in->ino, in);
    return (ssize_t)len;
}

/* Truncate the on-disk inode to `size`: free trailing data blocks (and the
 * indirect block when no longer needed), zero the remainder of the last kept
 * block, and persist. */
static int frfs_truncate(struct fs_inode *in, u64 size)
{
    u8 block[4096];
    u32 kept, nblocks;
    int r;

    if (!in || !(in->mode & FS_IFREG))
        return -EISDIR;
    if (size > in->size)
        return fs_write_inode_data(in, in->size, NULL,
                                   0) < 0 ? -EIO : (int)(size == in->size ? 0 : -EINVAL);

    nblocks = (u32)((in->size + frfs.block_size - 1) / frfs.block_size);
    kept = (u32)((size + frfs.block_size - 1) / frfs.block_size);

    /* Free blocks from the end of the extent list. */
    for (u32 i = kept; i < nblocks; i++) {
        u32 b = inode_block_at(in, i, block);

        if (b)
            frfs_clear_bitmap(FRFS_BM_BLOCK, b);
    }
    /* Rewrite the pointer list without the trailing blocks. */
    if (kept <= 12) {
        memset(in->direct + kept, 0,
               (12 - kept) * sizeof(in->direct[0]));
    } else {
        /* keep the direct pointers; the indirect block stays (still needed). */
    }
    if (kept <= 12 && in->indirect) {
        frfs_clear_bitmap(FRFS_BM_BLOCK, in->indirect);
        in->indirect = 0;
    } else if (kept > 12 && nblocks <= 12) {
        frfs_clear_bitmap(FRFS_BM_BLOCK, in->indirect);
        in->indirect = 0;
    }

    /* Zero the tail of the last kept block so a short read sees zeroes. */
    if (kept && size % frfs.block_size) {
        u32 b = inode_block_at(in, kept - 1, block);

        if (b) {
            size_t tail = (size_t)(size % frfs.block_size);

            r = frfs_read_block(b, block);
            if (r < 0)
                return r;
            memset(block + tail, 0, frfs.block_size - tail);
            r = frfs_write_block(b, block);
            if (r < 0)
                return r;
        }
    }

    in->size = size;
    in->blocks = frfs_nblocks_for(in);
    return frfs_write_inode(in->ino, in);
}

static int frfs_read_inode(u32 ino, struct fs_inode *out)
{
    u8 block[4096];
    u64 byte_off;
    u32 blk;
    size_t within;
    struct frfs_disk_inode di;
    int r;

    if (!frfs_mounted)
        return -EIO;
    if (ino == 0 || ino > frfs.inode_count)
        return -EINVAL;

    byte_off = (u64)(ino - 1) * frfs.inode_size;
    blk = frfs.inode_table_block + (u32)(byte_off / frfs.block_size);
    within = (size_t)(byte_off % frfs.block_size);
    if (within + sizeof(di) > frfs.block_size)
        return -EIO;

    r = frfs_read_block(blk, block);
    if (r < 0)
        return r;
    memcpy(&di, block + within, sizeof(di));

    out->ino = ino;
    out->mode = di.mode;
    out->nlink = di.nlink;
    out->size = di.size;
    out->blocks = di.blocks;
    memcpy(out->direct, di.direct, sizeof(out->direct));
    out->indirect = di.indirect;
    return 0;
}

ssize_t fs_read_inode_data(const struct fs_inode *in, u64 off, void *buf,
                           size_t len)
{
    u8 block[4096];
    u8 indirect[4096];
    size_t done = 0;

    if (!in || off >= in->size)
        return 0;
    if (len > in->size - off)
        len = (size_t)(in->size - off);

    while (done < len) {
        u64 pos = off + done;
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        size_t n = frfs.block_size - within;
        u32 b;

        if (n > len - done)
            n = len - done;

        b = inode_block_at(in, index, indirect);
        if (b == 0) {
            /* A hole reads as zeroes, the same as an unwritten tail. */
            memset((u8 *)buf + done, 0, n);
            done += n;
            continue;
        }
        if (frfs_read_block(b, block) < 0)
            return done ? (ssize_t)done : -EIO;
        memcpy((u8 *)buf + done, block + within, n);
        done += n;
    }
    return (ssize_t)done;
}

int fs_read_all(const struct fs_inode *in, void **buf, size_t *size)
{
    void *p;
    size_t bytes;
    ssize_t n;

    if (!in)
        return -EINVAL;
    if (!(in->mode & FS_IFREG))
        return -EISDIR;
    if (in->size > (u64)SIZE_MAX)
        return -EFBIG;

    bytes = (size_t)in->size;
    p = kmalloc(bytes ? bytes : 1);
    if (!p)
        return -ENOMEM;
    n = bytes ? fs_read_inode_data(in, 0, p, bytes) : 0;
    if (n < 0) {
        kfree(p, bytes ? bytes : 1);
        return (int)n;
    }
    *buf = p;
    *size = (size_t)n;
    return 0;
}

/* Look up one name in a directory inode. */
static int frfs_lookup(const struct fs_inode *dir, const char *name,
                       size_t name_len, struct fs_inode *out)
{
    u8 block[4096];
    u8 indirect[4096];
    u64 pos = 0;

    while (pos < dir->size) {
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        u32 b = inode_block_at(dir, index, indirect);
        struct frfs_dirent *de;
        int r;

        if (b == 0) {
            pos = (u64)(index + 1) * frfs.block_size;
            continue;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
        if (within > frfs.block_size - sizeof(*de))
            return -EIO;
        de = (struct frfs_dirent *)(block + within);
        if (de->rec_len < sizeof(*de) ||
            de->rec_len > frfs.block_size - within ||
            de->name_len > de->rec_len - sizeof(*de))
            return -EIO;
        if (de->ino && de->name_len == name_len &&
            memcmp(de->name, name, name_len) == 0)
            return frfs_read_inode(de->ino, out);
        pos += de->rec_len;
    }
    return -ENOENT;
}

/* Add an entry (name -> ino, with dirent type) to directory `dir`, growing a
 * data block as needed and persisting both.
 *
 * On-disk directories use mkfs's convention: every record within a block is
 * aligned to 4 bytes, and the FINAL record of the last used block extends
 * (absorbs) to the block's end. Appending therefore first shrinks that final
 * record back to its natural size, parks the new record in the freed space if
 * it fits, and re-absorbs the block tail onto the new record. If it does not
 * fit, a fresh block is allocated and the new record absorbs the whole of it.
 * dir->size is always a block boundary. */
static int frfs_add_entry(struct fs_inode *dir, const char *name,
                          size_t name_len, u32 ino, u8 type)
{
    u8 block[4096];
    u8 indirect[4096];
    struct frfs_dirent *de;
    u32 need, index, b;
    u64 pos;
    int r;

    if (name_len > 255)
        return -ENAMETOOLONG;
    need = FRFS_ALIGN_UP(8u + (u32)name_len, 4u);

    /* Find the last block and the offset immediately after its last record;
     * that record usually absorbs the rest of the block. */
    index = 0;
    b = 0;
    pos = 0;
    {
        u64 p = 0;

        while (p < dir->size) {
            u32 i = (u32)(p / frfs.block_size);
            size_t within = (size_t)(p % frfs.block_size);
            u32 cur = inode_block_at(dir, i, indirect);

            if (cur == 0) {
                p = (u64)(i + 1) * frfs.block_size;
                continue;
            }
            r = frfs_read_block(cur, block);
            if (r < 0)
                return r;
            index = i;
            b = cur;
            pos = (u64)i * frfs.block_size + (u64)within;
            while (within < frfs.block_size) {
                if (within > frfs.block_size - sizeof(*de))
                    return -EIO;
                de = (struct frfs_dirent *)(block + within);
                if (de->rec_len < sizeof(*de) ||
                    de->rec_len > frfs.block_size - within ||
                    de->name_len > de->rec_len - sizeof(*de))
                    return -EIO;
                within += de->rec_len;
                pos = (u64)i * frfs.block_size + (u64)within;
            }
            p = pos;
        }
    }

    if (b == 0) {
        /* Empty directory: allocate its first data block. */
        r = frfs_alloc_from_bitmap(FRFS_BM_BLOCK, frfs.data_block_start, &b);
        if (r < 0)
            return r;
        memset(block, 0, sizeof(block));
        r = frfs_set_data_block(dir, (u32)pos / frfs.block_size, b);
        if (r < 0) {
            frfs_clear_bitmap(FRFS_BM_BLOCK, b);
            return r;
        }
        index = (u32)pos / frfs.block_size;
    } else {
        /* Shrink the absorbing final record back to its natural size. */
        size_t within = (size_t)(pos % frfs.block_size);
        size_t start = 0, last_start = 0;
        size_t natural;

        (void)within;
        /* Walk to the last record through the block head. */
        {
            size_t w = 0;

            while (w < frfs.block_size) {
                de = (struct frfs_dirent *)(block + w);
                if (de->rec_len == 0 || de->rec_len > frfs.block_size - w)
                    break;
                last_start = w;
                w += de->rec_len;
            }
        }
        if (last_start + sizeof(*de) > frfs.block_size)
            return -EIO;
        de = (struct frfs_dirent *)(block + last_start);
        natural = FRFS_ALIGN_UP(8u + (u32)de->name_len, 4u);
        if (natural != de->rec_len) {
            /* reclaim the absorbed tail before placing anything */
            de->rec_len = (u16)natural;
            r = frfs_write_block(b, block);
            if (r < 0)
                return r;
        }
        pos = (u64)index * frfs.block_size + (u64)(last_start + natural);
        start = last_start;
        (void)start;
    }

    /* If the shrunk tail cannot hold the new record, allocate a fresh block. */
    if (pos % frfs.block_size + need > frfs.block_size) {
        u32 nb;

        r = frfs_alloc_from_bitmap(FRFS_BM_BLOCK, frfs.data_block_start, &nb);
        if (r < 0)
            return r;
        memset(block, 0, sizeof(block));
        r = frfs_set_data_block(dir, (u32)(pos / frfs.block_size), nb);
        if (r < 0) {
            frfs_clear_bitmap(FRFS_BM_BLOCK, nb);
            return r;
        }
        index = (u32)(pos / frfs.block_size);
        b = nb;
        pos = (u64)index * frfs.block_size;
    } else if (pos % frfs.block_size != 0) {
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
    }

    /* Place the new record and absorb the rest of the block onto it. */
    de = (struct frfs_dirent *)(block + (size_t)(pos % frfs.block_size));
    de->ino = ino;
    de->name_len = (u8)name_len;
    de->type = type;
    memcpy(de->name, name, name_len);
    {
        size_t rest = frfs.block_size - (size_t)(pos % frfs.block_size);

        de->rec_len = (u16)rest;
        if (rest > need)
            memset((u8 *)de + need, 0, rest - need);
    }

    r = frfs_write_block(b, block);
    if (r < 0)
        return r;

    pos = (u64)(index + 1) * frfs.block_size;
    if (pos > dir->size) {
        dir->size = pos;
        dir->blocks = frfs_nblocks_for(dir);
    }
    return frfs_write_inode(dir->ino, dir);
}

/* Remove one entry from `dir`, returning its ino. Marking a record ino=0 lets
 * the readers (which skip ino==0) treat it as a hole. */
static int frfs_remove_entry(struct fs_inode *dir, const char *name,
                            size_t name_len, u32 *out_ino)
{
    u8 block[4096];
    u8 indirect[4096];
    u64 pos = 0;

    while (pos < dir->size) {
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        u32 b = inode_block_at(dir, index, indirect);
        struct frfs_dirent *de;
        int r;

        if (b == 0) {
            pos = (u64)(index + 1) * frfs.block_size;
            continue;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
        if (within > frfs.block_size - sizeof(*de))
            return -EIO;
        de = (struct frfs_dirent *)(block + within);
        if (de->rec_len < sizeof(*de) ||
            de->rec_len > frfs.block_size - within ||
            de->name_len > de->rec_len - sizeof(*de))
            return -EIO;
        if (de->ino && de->name_len == name_len &&
            memcmp(de->name, name, name_len) == 0) {
            *out_ino = de->ino;
            de->ino = 0;
            r = frfs_write_block(b, block);
            if (r < 0)
                return r;
            return 0;
        }
        pos += de->rec_len;
    }
    return -ENOENT;
}

/* Allocate a brand-new on-disk inode number and initialise its inode-table
 * record. Returns the ino, or -errno. */
static int frfs_alloc_inode(u32 *ino_out)
{
    u32 ino;
    int r;

    r = frfs_alloc_from_bitmap(FRFS_BM_INODE, 1, &ino);
    if (r < 0)
        return r;
    {
        struct fs_inode in;

        memset(&in, 0, sizeof(in));
        in.ino = ino;
        r = frfs_write_inode(ino, &in);
        if (r < 0) {
            frfs_clear_bitmap(FRFS_BM_INODE, ino);
            return r;
        }
    }
    *ino_out = ino;
    return 0;
}

/* Free every data block (direct + indirect) owned by `in`, leaving the inode
 * table record and inode bitmap untouched (caller frees the ino itself). */
static void frfs_free_inode_blocks(struct fs_inode *in)
{
    u8 block[4096], indirect[4096];
    u32 b;

    for (u32 i = 0; i < 12; i++) {
        b = inode_block_at(in, i, indirect);
        if (b)
            frfs_clear_bitmap(FRFS_BM_BLOCK, b);
    }
    if (in->indirect) {
        frfs_read_block(in->indirect, indirect);
        u32 *ptrs = (u32 *)indirect;

        for (u32 i = 0; i < 4096 / sizeof(u32); i++)
            if (ptrs[i])
                frfs_clear_bitmap(FRFS_BM_BLOCK, ptrs[i]);
        frfs_clear_bitmap(FRFS_BM_BLOCK, in->indirect);
    }
    (void)block;
}

/* Re-read the on-disk inode into *out so the caller's copy matches disk. */
static int frfs_read_inode_into(u32 ino, struct fs_inode *out)
{
    return frfs_read_inode(ino, out);
}

int fs_path_lookup(const char *path, struct fs_inode *out)
{
    struct fs_inode cur;
    char name[256];
    const char *p = path;
    int r;

    if (!frfs_mounted)
        return -ENOENT;
    if (!path || !*path)
        return -ENOENT;

    r = frfs_read_inode(frfs.root_ino, &cur);
    if (r < 0)
        return r;

    while (*p) {
        size_t len = 0;

        while (*p == '/')
            p++;
        if (!*p)
            break;
        while (*p && *p != '/') {
            if (len + 1 >= sizeof(name))
                return -ENAMETOOLONG;
            name[len++] = *p++;
        }
        name[len] = '\0';

        if (!(cur.mode & FS_IFDIR))
            return -ENOTDIR;
        r = frfs_lookup(&cur, name, len, out);
        if (r < 0)
            return r;
        cur = *out;
    }
    *out = cur;
    return 0;
}

int fs_read_inode(u32 ino, struct fs_inode *out)
{
    return frfs_read_inode(ino, out);
}

bool fs_mounted(void)
{
    return frfs_mounted;
}

/* Scan the block devices for one carrying an FrFS superblock and fill the
 * `frfs` geometry globals. Returns 0 and sets frfs_mounted, or -errno. */
static int frfs_scan(void)
{
    u8 sb[BLOCK_SECTOR_SIZE];
    struct frfs_superblock s;
    int count;

    if (frfs_mounted)
        return 0;

    count = block_init();

    for (int i = 0; i < count; i++) {
        struct block_device *dev = block_device_at(i);

        if (!dev || block_read(dev, 0, 1, sb) < 0)
            continue;
        memcpy(&s, sb, sizeof(s));
        if (s.magic != FRFS_MAGIC)
            continue;
        if (s.version != 1 || s.block_size != 4096 ||
            s.inode_size != 128 || s.root_inode == 0) {
            klog_emit(KLOG_WARN, "frfs", "%s: unsupported FrFS image "
                      "(version %u, block %u, inode %u)",
                      dev->name, s.version, s.block_size, s.inode_size);
            continue;
        }
        frfs.dev = dev;
        frfs.block_size = s.block_size;
        frfs.total_blocks = s.total_blocks;
        frfs.inode_count = s.inode_count;
        frfs.inode_size = s.inode_size;
        frfs.inode_table_block = s.inode_table_block;
        frfs.inode_bitmap_block = s.inode_bitmap_block;
        frfs.block_bitmap_block = s.block_bitmap_block;
        frfs.data_block_start = s.data_block_start;
        frfs.root_ino = s.root_inode;
        frfs_mounted = true;
        klog_emit(KLOG_INFO, "frfs",
                  "mounted %s: %u blocks of %u bytes, %u inodes, root %u",
                  dev->name, s.total_blocks, s.block_size,
                  s.inode_count, s.root_inode);
        return 0;
    }

    klog_emit(KLOG_WARN, "frfs", "no FrFS volume found");
    return -ENOENT;
}

int fs_mount_root(void)
{
    return frfs_scan();
}

/* Fill a kstat from an inode's metadata (stat, lstat, fstat). */
int fs_inode_stat(const struct fs_inode *in, struct kstat *st)
{
    if (!in)
        return -EBADF;
    memset(st, 0, sizeof(*st));
    st->size = in->size;
    st->blksize = frfs.block_size;
    st->blocks = in->blocks;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    return 0;
}

/* =============================================== VFS driver (frfs) ==========
 *
 * The syscalls and exec speak to the VFS (vfs.h); this is that driver. It
 * keeps the block-level reading primitives above and re-publishes each on-disk
 * inode as a vfs_inode whose i_private is a copy of the on-disk metadata.
 * Read-only: the inode op table has no create/mkdir/write, so write attempts
 * fail with EROFS from the shared vfs_file_ops.
 */

static struct vfs_super *frfs_vfs_sb;
static const struct inode_ops frfs_inode_ops;

/* Build a vfs_inode wrapping on-disk metadata `src` on superblock `sb`.
 * Returns a new-ref inode or NULL. */
static struct vfs_inode *frfs_vfs_mkinode(struct vfs_super *sb,
                                          const struct fs_inode *src)
{
    struct fs_inode *copy = kmalloc(sizeof(*copy));
    struct vfs_inode *in;

    if (!copy)
        return NULL;
    *copy = *src;
    in = vfs_inode_create(sb);
    if (!in) {
        kfree(copy, sizeof(*copy));
        return NULL;
    }
    in->mode = src->mode;
    in->nlink = src->nlink;
    in->size = src->size;
    in->blocks = src->blocks;
    in->ino = src->ino;
    in->i_private = copy;
    in->i_ops = &frfs_inode_ops;
    in->i_fops = &vfs_file_ops;
    return in;
}

static int frfs_vfs_lookup(struct vfs_inode *dir, const char *name,
                           struct vfs_inode **out)
{
    struct fs_inode child;

    if (!dir || !(dir->mode & VFS_IFDIR))
        return -ENOTDIR;
    if (!dir->i_private)
        return -ENOENT;
    if (frfs_lookup(dir->i_private, name, strlen(name), &child) < 0)
        return -ENOENT;
    *out = frfs_vfs_mkinode(dir->i_sb, &child);
    return *out ? 0 : -ENOMEM;
}

static ssize_t frfs_vfs_read(struct vfs_inode *in, u64 off, void *buf,
                             size_t len)
{
    if (!in || (in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    return fs_read_inode_data(in->i_private, off, buf, len);
}

static int frfs_vfs_getattr(struct vfs_inode *in, struct kstat *st)
{
    return fs_inode_stat(in->i_private, st);
}

static int frfs_vfs_readdir(struct vfs_inode *dir, u64 *pos,
                            struct kdirent *out, size_t cap)
{
    struct fs_inode *in = dir ? dir->i_private : NULL;
    u8 block[4096];
    u8 indirect[4096];
    u64 p = *pos;

    if (!in || !(in->mode & FS_IFDIR))
        return -ENOTDIR;

    while (p < in->size) {
        u32 index = (u32)(p / frfs.block_size);
        size_t within = (size_t)(p % frfs.block_size);
        u32 b = inode_block_at(in, index, indirect);
        struct frfs_dirent *de;
        int r;

        if (b == 0) {
            p = (u64)(index + 1) * frfs.block_size;
            continue;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
        if (within > frfs.block_size - sizeof(*de))
            return -EIO;
        de = (struct frfs_dirent *)(block + within);
        if (de->rec_len < sizeof(*de) ||
            de->rec_len > frfs.block_size - within ||
            de->name_len > de->rec_len - sizeof(*de))
            return -EIO;
        if (de->ino == 0) {
            p += de->rec_len;
            continue;
        }
        if (sizeof(*out) + (size_t)de->name_len + 1 > cap)
            return -EINVAL;
        out->d_ino = de->ino;
        out->d_off = (s64)(p + de->rec_len);
        out->d_reclen = (u16)(sizeof(*out) + de->name_len);
        out->d_type = de->type == 2 ? 4 : 8;   /* DT_DIR : DT_REG */
        out->d_namlen = de->name_len;
        memcpy(out->d_name, de->name, de->name_len);
        out->d_name[de->name_len] = '\0';
        *pos = p + de->rec_len;
        return 1;
    }
    return 0;
}

/* Sync the on-disk inode from the vfs_inode's cached copy. */
static int frfs_sync_inode(struct vfs_inode *in)
{
    if (!in || !in->i_private)
        return -EINVAL;
    return frfs_write_inode(in->ino, in->i_private);
}

static ssize_t frfs_vfs_write(struct vfs_inode *in, u64 off, const void *buf,
                              size_t len)
{
    ssize_t n;

    if (!in || !in->i_private)
        return -EINVAL;
    n = fs_write_inode_data(in->i_private, off, buf, len);
    if (n >= 0) {
        /* The inode_ops copy carries size/blocks; re-sync this vfs_inode. */
        in->size = ((struct fs_inode *)in->i_private)->size;
        in->blocks = ((struct fs_inode *)in->i_private)->blocks;
    }
    return n;
}

static int frfs_vfs_truncate(struct vfs_inode *in, u64 size)
{
    int r;

    if (!in || !in->i_private)
        return -EINVAL;
    r = frfs_truncate(in->i_private, size);
    if (r == 0) {
        in->size = ((struct fs_inode *)in->i_private)->size;
        in->blocks = ((struct fs_inode *)in->i_private)->blocks;
    }
    return r;
}

static int frfs_vfs_setattr(struct vfs_inode *in, u32 mode, u32 uid, u32 gid)
{
    struct fs_inode *fi;

    if (!in || !in->i_private)
        return -EINVAL;
    fi = in->i_private;
    if (mode != (u32)-1)
        fi->mode = (fi->mode & FS_IFMT) | (mode & 07777);
    (void)uid;
    (void)gid;
    in->mode = fi->mode;
    return frfs_write_inode(fi->ino, fi);
}

static int frfs_vfs_create(struct vfs_inode *dir, const char *name, u32 mode,
                           struct vfs_inode **out)
{
    struct fs_inode *din = dir ? dir->i_private : NULL;
    struct fs_inode nin;
    u32 ino;
    int r;

    if (!din || !(din->mode & FS_IFDIR))
        return -ENOTDIR;
    if (frfs_lookup(din, name, strlen(name), &nin) == 0)
        return -EEXIST;

    r = frfs_alloc_inode(&ino);
    if (r < 0)
        return r;
    memset(&nin, 0, sizeof(nin));
    nin.ino = ino;
    nin.mode = FS_IFREG | (mode & 07777);
    nin.nlink = 1;
    r = frfs_write_inode(ino, &nin);
    if (r < 0) {
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        return r;
    }
    r = frfs_add_entry(din, name, strlen(name), ino, 8 /* DT_REG */);
    if (r < 0) {
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        /* best effort: reclaim any blocks the failed add allocated */
        frfs_free_inode_blocks(&nin);
        return r;
    }
    dir->size = din->size;
    dir->blocks = din->blocks;

    if (frfs_read_inode(ino, &nin) < 0)
        return -EIO;
    *out = frfs_vfs_mkinode(dir->i_sb, &nin);
    return *out ? 0 : -ENOMEM;
}

static int frfs_vfs_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    struct fs_inode *din = dir ? dir->i_private : NULL;
    struct fs_inode nin;
    u32 ino;
    int r;

    if (!din || !(din->mode & FS_IFDIR))
        return -ENOTDIR;
    if (frfs_lookup(din, name, strlen(name), &nin) == 0)
        return -EEXIST;

    r = frfs_alloc_inode(&ino);
    if (r < 0)
        return r;
    memset(&nin, 0, sizeof(nin));
    nin.ino = ino;
    nin.mode = FS_IFDIR | (mode & 07777);
    nin.nlink = 2;
    r = frfs_write_inode(ino, &nin);
    if (r < 0) {
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        return r;
    }
    r = frfs_add_entry(din, name, strlen(name), ino, 2 /* DT_DIR */);
    if (r < 0) {
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        return r;
    }
    dir->size = din->size;
    dir->blocks = din->blocks;
    return 0;
}

static int frfs_vfs_unlink(struct vfs_inode *dir, const char *name)
{
    struct fs_inode *din = dir ? dir->i_private : NULL;
    struct fs_inode victim;
    u32 ino;
    int r;

    if (!din || !(din->mode & FS_IFDIR))
        return -ENOTDIR;
    r = frfs_remove_entry(din, name, strlen(name), &ino);
    if (r < 0)
        return r;
    if (frfs_read_inode(ino, &victim) == 0) {
        victim.nlink--;
        if (victim.nlink == 0) {
            frfs_free_inode_blocks(&victim);
            frfs_clear_bitmap(FRFS_BM_INODE, ino);
        } else {
            frfs_write_inode(ino, &victim);
        }
    }
    dir->size = din->size;
    return 0;
}

static int frfs_vfs_rmdir(struct vfs_inode *dir, const char *name)
{
    struct fs_inode *din = dir ? dir->i_private : NULL;
    struct fs_inode victim;
    u32 ino;
    int r;

    if (!din || !(din->mode & FS_IFDIR))
        return -ENOTDIR;
    if (frfs_lookup(din, name, strlen(name), &victim) < 0)
        return -ENOENT;
    if (!(victim.mode & FS_IFDIR))
        return -ENOTDIR;
    /* count live entries via the raw dirent walk (. and .. don't count) */
    {
        u8 block[4096], indirect[4096];
        u64 pos = 0;
        int live = 0;

        while (pos < victim.size) {
            u32 bi = (u32)(pos / frfs.block_size);
            u32 b = inode_block_at(&victim, bi, indirect);

            if (b) {
                if (frfs_read_block(b, block) < 0)
                    return -EIO;
                size_t within = 0;
                struct frfs_dirent *de;

                while (within < frfs.block_size) {
                    de = (struct frfs_dirent *)(block + within);
                    if (de->rec_len == 0 ||
                        de->rec_len > frfs.block_size - within)
                        break;
                    if (de->ino) {
                        if (strcmp(de->name, ".") == 0 ||
                            strcmp(de->name, "..") == 0) {
                            /* count nothing */
                        } else
                            live++;
                    }
                    within += de->rec_len;
                }
            }
            pos += frfs.block_size;
        }
        if (live)
            return -ENOTEMPTY;
    }

    r = frfs_remove_entry(din, name, strlen(name), &ino);
    if (r < 0)
        return r;
    frfs_free_inode_blocks(&victim);
    frfs_clear_bitmap(FRFS_BM_INODE, victim.ino);
    dir->size = din->size;
    return 0;
}

static int frfs_vfs_rename(struct vfs_inode *odir, const char *oname,
                           struct vfs_inode *ndir, const char *nname)
{
    struct fs_inode *odin = odir ? odir->i_private : NULL;
    struct fs_inode *ndin = ndir ? ndir->i_private : NULL;
    struct fs_inode moved;
    u32 ino;
    int r;

    if (!odin || !ndin)
        return -EINVAL;
    r = frfs_remove_entry(odin, oname, strlen(oname), &ino);
    if (r < 0)
        return r;
    if (frfs_read_inode(ino, &moved) < 0)
        return -EIO;

    /* If the target exists and is a file, drop it; a directory with entries
     * is refused. */
    if (frfs_lookup(ndin, nname, strlen(nname), &moved) == 0) {
        struct fs_inode tgt;

        if (frfs_read_inode(moved.ino, &tgt) == 0 &&
            (tgt.mode & FS_IFDIR)) {
            frfs_add_entry(odin, oname, strlen(oname), ino,
                           (moved.mode & FS_IFDIR) ? 2 : 8);
            return -EISDIR;
        }
        frfs_vfs_unlink(ndir, nname);
    }

    r = frfs_add_entry(ndin, nname, strlen(nname), ino,
                       (moved.mode & FS_IFDIR) ? 2 : 8);
    if (r < 0) {
        /* put the source back so a failed rename is not a lost name */
        frfs_add_entry(odin, oname, strlen(oname), ino,
                       (moved.mode & FS_IFDIR) ? 2 : 8);
        return r;
    }
    odir->size = odin->size;
    odir->blocks = odin->blocks;
    ndir->size = ndin->size;
    ndir->blocks = ndin->blocks;
    return 0;
}

static int frfs_vfs_symlink(struct vfs_inode *dir, const char *name,
                            const char *target)
{
    struct fs_inode *din = dir ? dir->i_private : NULL;
    struct fs_inode nin;
    u32 ino;
    size_t tlen = strlen(target);
    int r;

    if (!din || !(din->mode & FS_IFDIR))
        return -ENOTDIR;
    if (frfs_lookup(din, name, strlen(name), &nin) == 0)
        return -EEXIST;

    r = frfs_alloc_inode(&ino);
    if (r < 0)
        return r;
    memset(&nin, 0, sizeof(nin));
    nin.ino = ino;
    nin.mode = 0120000 | 0777;
    nin.nlink = 1;
    r = frfs_write_inode(ino, &nin);
    if (r < 0) {
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        return r;
    }
    if (tlen) {
        r = (int)fs_write_inode_data(&nin, 0, target, tlen);
        if (r < 0) {
            frfs_free_inode_blocks(&nin);
            frfs_clear_bitmap(FRFS_BM_INODE, ino);
            return r;
        }
    }
    r = frfs_add_entry(din, name, strlen(name), ino, 10 /* DT_LNK */);
    if (r < 0) {
        frfs_free_inode_blocks(&nin);
        frfs_clear_bitmap(FRFS_BM_INODE, ino);
        return r;
    }
    dir->size = din->size;
    return 0;
}

static ssize_t frfs_vfs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    struct fs_inode *fi = in ? in->i_private : NULL;

    if (!fi)
        return -EINVAL;
    return fs_read_inode_data(fi, 0, buf, cap);
}

static void frfs_vfs_iput(struct vfs_inode *in)
{
    if (in && in->i_private)
        kfree(in->i_private, sizeof(struct fs_inode));
    in->i_private = NULL;
}

static const struct inode_ops frfs_inode_ops = {
    .lookup  = frfs_vfs_lookup,
    .create  = frfs_vfs_create,
    .mkdir   = frfs_vfs_mkdir,
    .rmdir   = frfs_vfs_rmdir,
    .unlink  = frfs_vfs_unlink,
    .rename  = frfs_vfs_rename,
    .symlink = frfs_vfs_symlink,
    .readlink = frfs_vfs_readlink,
    .read    = frfs_vfs_read,
    .write   = frfs_vfs_write,
    .truncate = frfs_vfs_truncate,
    .setattr = frfs_vfs_setattr,
    .getattr = frfs_vfs_getattr,
    .readdir = frfs_vfs_readdir,
    .iput    = frfs_vfs_iput,
};

static int frfs_mount(struct fs_type *fs, const char *devname,
                      struct vfs_mount **mount_ret)
{
    struct vfs_super *sb;
    struct fs_inode root_disk;
    struct vfs_inode *root;
    struct vfs_dentry *rootd;
    struct vfs_mount *mnt;

    (void)fs;
    (void)devname;
    if (frfs_scan() < 0)
        return -ENODEV;

    sb = kmalloc_zeroed(sizeof(*sb));
    mnt = kmalloc_zeroed(sizeof(*mnt));
    if (!sb || !mnt) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    sb->s_magic = FRFS_MAGIC;
    sb->s_flags = 0;      /* writable: FrFS now supports create/write/... */
    sb->s_blocksize = frfs.block_size;
    sb->s_name = "frfs";
    spinlock_init(&sb->s_lock);
    list_init(&sb->s_inodes);

    if (frfs_read_inode(frfs.root_ino, &root_disk) < 0) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -EIO;
    }
    root = frfs_vfs_mkinode(sb, &root_disk);
    if (!root) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    rootd = vfs_dentry_create(root, "/", NULL);
    if (!rootd) {
        vfs_inode_put(root);
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    root->i_dentry = rootd;
    sb->s_root_inode = root;
    frfs_vfs_sb = sb;

    mnt->mnt_sb = sb;
    mnt->mnt_root = rootd;
    *mount_ret = mnt;
    return 0;
}

static struct fs_type frfs_type = {
    .name  = "frfs",
    .mount = frfs_mount,
};

/* Called early in main(); registers the root filesystem driver and mounts the
 * read-only volume. */
void vfs_init_frfs(void)
{
    vfs_register_type(&frfs_type);
}
