/*
 * frfs.c - the FrFS on-disk filesystem, a read-write VFS driver.
 *
 * Layout (tools/mkfs.py writes it, tools/fsck_frfs.py checks it):
 *   block 0            superblock
 *   block 1            inode bitmap  (bit n = inode n; inode 0 is never used)
 *   block 2            block bitmap  (bit n = block n)
 *   block 3..          inode table, 128 bytes per inode, inode 1 first
 *   data_block_start.. data blocks, 12 direct per inode plus one single
 *                      indirect block
 *
 * A directory is a sequence of blocks fully tiled by records: every record's
 * rec_len reaches the next one and the last reaches the end of the block. A
 * record with ino 0 is free space. Names never cross a block.
 *
 * The VFS calls every operation here under vfs_lock(), which is what makes the
 * volume's caches and bitmaps safe without a lock of their own. The VFS has
 * also already checked names, types and mount boundaries (see struct inode_ops).
 *
 * An inode exists once in memory (frfs_iget), so every name and descriptor sees
 * the same size and block pointers. Its storage is released when the last
 * reference goes and nlink is 0, so an unlinked file stays usable while open.
 *
 * There is no journal. Every operation writes through to the drive, ordered so
 * that a kernel crash can leak space but never leaves two owners for a block or
 * a name without an inode: a bitmap bit is set on disk before anything points
 * at what it covers, and cleared only after the last pointer is gone. Unlinked
 * inodes a crash left behind are reclaimed at mount. Only fsync flushes the
 * drive's own cache, so a power failure can still lose or reorder recent writes.
 */
#include <block.h>
#include <module.h>
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <process.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

KLOG_SUBSYSTEM("frfs");

#define FRFS_MAGIC       0x53465246u
#define FRFS_VERSION     1u
#define FRFS_BLOCK_SIZE  4096u
#define FRFS_SECTORS     (FRFS_BLOCK_SIZE / BLOCK_SECTOR_SIZE)
#define FRFS_NDIRECT     12u
#define FRFS_NINDIRECT   (FRFS_BLOCK_SIZE / sizeof(u32))
#define FRFS_MAX_SIZE    ((u64)(FRFS_NDIRECT + FRFS_NINDIRECT) * FRFS_BLOCK_SIZE)
#define FRFS_BITMAP_BITS (FRFS_BLOCK_SIZE * 8u)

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
    u64 blocks;          /* 512-byte units, indirect block included */
    u32 mtime;           /* seconds since 1970, until 2106 */
    u32 flags;
    u32 direct[FRFS_NDIRECT];
    u32 indirect;
    u32 atime;
    u32 ctime;
    u32 atime_nsec;
    u32 mtime_nsec;
    u32 ctime_nsec;
    u32 reserved[5];
} __attribute__((packed));

_Static_assert(sizeof(struct frfs_disk_inode) == 128, "FrFS inode is 128 bytes");

#define FRFS_INODES_PER_BLOCK (FRFS_BLOCK_SIZE / sizeof(struct frfs_disk_inode))

struct frfs_dirent {
    u32 ino;
    u16 rec_len;
    u8 name_len;
    u8 type;
    char name[];
} __attribute__((packed));

/* frfs_dirent.type */
enum {
    FRFS_FT_REG = 1,
    FRFS_FT_DIR = 2,
    FRFS_FT_LNK = 3,
};

/*
 * One write-through cached block per kind of access. A block has one role for
 * as long as it is allocated, so two entries never alias; freeing a block drops
 * it from every entry. A pointer into an entry is valid until the next fetch
 * for the same role.
 */
enum frfs_role {
    FRFS_ITABLE,
    FRFS_INDIRECT,
    FRFS_DIR,
    FRFS_DATA,
    FRFS_ROLES,
};

struct frfs_cached {
    u32 block;           /* 0 = empty; block 0 is the superblock */
    u8 *data;
};

struct frfs_bitmap {
    u32 block;           /* where it lives on disk */
    u32 first;           /* lowest index that may be allocated */
    u32 limit;           /* one past the highest */
    u32 hint;            /* where the next search starts */
    bool dirty;
    u8 *bits;
};

struct frfs_volume {
    struct block_device *dev;
    u32 total_blocks;
    u32 inode_count;
    u32 inode_table_block;
    u32 data_block_start;
    u32 root_ino;
    struct frfs_bitmap inodes;
    struct frfs_bitmap blocks;
    struct frfs_cached cache[FRFS_ROLES];
};

/* The part of an inode the generic vfs_inode has no field for. */
struct frfs_inode {
    u32 flags;
    u32 direct[FRFS_NDIRECT];
    u32 indirect;
};

static const struct inode_ops frfs_inode_ops;

static struct frfs_volume *frfs_vol(const struct vfs_inode *in)
{
    return in->i_sb->s_private;
}

static struct frfs_inode *frfs_i(const struct vfs_inode *in)
{
    return in->i_private;
}

static bool frfs_is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

/* A time on the disk is in two halves. */
static u64 frfs_time(u32 sec, u32 nsec)
{
    return sec * NSEC_PER_SEC + nsec;
}

/* ----------------------------------------------------------------- blocks -- */

static int frfs_read_raw(struct frfs_volume *vol, u32 block, void *buf)
{
    if (block >= vol->total_blocks)
        return -EIO;
    return block_read(vol->dev, (u64)block * FRFS_SECTORS, FRFS_SECTORS,
                      buf) < 0 ? -EIO : 0;
}

static int frfs_write_raw(struct frfs_volume *vol, u32 block, const void *buf)
{
    if (block >= vol->total_blocks)
        return -EIO;
    return block_write(vol->dev, (u64)block * FRFS_SECTORS, FRFS_SECTORS,
                       buf) < 0 ? -EIO : 0;
}

/* Bring `block` into the cache entry for `role`. */
static int frfs_fetch(struct frfs_volume *vol, enum frfs_role role, u32 block,
                      u8 **data)
{
    struct frfs_cached *c = &vol->cache[role];

    if (c->block != block) {
        int rc;

        c->block = 0;
        rc = frfs_read_raw(vol, block, c->data);
        if (rc < 0)
            return rc;
        c->block = block;
    }
    *data = c->data;
    return 0;
}

/* Take over the entry for a block about to be written in full: zeroed, and
 * without reading what is on disk. */
static u8 *frfs_fetch_zeroed(struct frfs_volume *vol, enum frfs_role role,
                             u32 block)
{
    struct frfs_cached *c = &vol->cache[role];

    memset(c->data, 0, FRFS_BLOCK_SIZE);
    c->block = block;
    return c->data;
}

/* Write the block cached for `role` back to disk. */
static int frfs_store(struct frfs_volume *vol, enum frfs_role role)
{
    struct frfs_cached *c = &vol->cache[role];
    int rc = frfs_write_raw(vol, c->block, c->data);

    if (rc < 0)
        c->block = 0;        /* memory and disk may differ: read it again */
    return rc;
}

/* ---------------------------------------------------------------- bitmaps -- */

static bool frfs_bitmap_test(const struct frfs_bitmap *bm, u32 i)
{
    return bm->bits[i / 8] & (1u << (i % 8));
}

static u32 frfs_bitmap_count_free(const struct frfs_bitmap *bm)
{
    u32 count = 0;

    for (u32 i = bm->first; i < bm->limit; i++)
        count += !frfs_bitmap_test(bm, i);
    return count;
}

static int frfs_bitmap_alloc(struct frfs_bitmap *bm, u32 *out)
{
    u32 i = bm->hint;

    for (u32 n = bm->first; n < bm->limit; n++, i++) {
        if (i >= bm->limit)
            i = bm->first;
        if (frfs_bitmap_test(bm, i))
            continue;
        bm->bits[i / 8] |= (u8)(1u << (i % 8));
        bm->dirty = true;
        bm->hint = i + 1;
        *out = i;
        return 0;
    }
    return -ENOSPC;
}

static void frfs_bitmap_free(struct frfs_bitmap *bm, u32 i)
{
    if (i < bm->first || i >= bm->limit || !frfs_bitmap_test(bm, i)) {
        klog(KLOG_ERROR, "corrupt volume: freeing %u, which is not allocated "
             "in the bitmap at block %u", i, bm->block);
        return;
    }
    bm->bits[i / 8] &= (u8)~(1u << (i % 8));
    bm->dirty = true;
    if (i < bm->hint)
        bm->hint = i;
}

static int frfs_bitmap_store(struct frfs_volume *vol, struct frfs_bitmap *bm)
{
    int rc;

    if (!bm->dirty)
        return 0;
    rc = frfs_write_raw(vol, bm->block, bm->bits);
    if (rc == 0)
        bm->dirty = false;
    return rc;
}

/* End a mutating operation: publish freed bits, now that nothing on disk points
 * at what they covered. */
static int frfs_commit(struct frfs_volume *vol)
{
    int rc = frfs_bitmap_store(vol, &vol->blocks);
    int irc = frfs_bitmap_store(vol, &vol->inodes);

    return rc < 0 ? rc : irc;
}

static void frfs_free_block(struct vfs_inode *in, u32 block)
{
    struct frfs_volume *vol = frfs_vol(in);

    for (int role = 0; role < FRFS_ROLES; role++)
        if (vol->cache[role].block == block)
            vol->cache[role].block = 0;
    frfs_bitmap_free(&vol->blocks, block);
    in->blocks -= FRFS_SECTORS;
}

/* Allocate a block for `in`, with its bitmap bit already on disk. */
static int frfs_alloc_block(struct vfs_inode *in, u32 *out)
{
    struct frfs_volume *vol = frfs_vol(in);
    int rc = frfs_bitmap_alloc(&vol->blocks, out);

    if (rc < 0)
        return rc;
    in->blocks += FRFS_SECTORS;
    rc = frfs_bitmap_store(vol, &vol->blocks);
    if (rc < 0)
        frfs_free_block(in, *out);
    return rc;
}

/* ----------------------------------------------------------------- inodes -- */

static int frfs_fetch_inode(struct frfs_volume *vol, u32 ino,
                            struct frfs_disk_inode **out)
{
    u32 index = ino - 1;
    u8 *data;
    int rc;

    if (ino == 0 || ino > vol->inode_count)
        return -EIO;
    rc = frfs_fetch(vol, FRFS_ITABLE,
                    vol->inode_table_block + index / FRFS_INODES_PER_BLOCK,
                    &data);
    if (rc < 0)
        return rc;
    *out = (struct frfs_disk_inode *)data + index % FRFS_INODES_PER_BLOCK;
    return 0;
}

static int frfs_store_inode(struct vfs_inode *in)
{
    struct frfs_inode *fi = frfs_i(in);
    struct frfs_disk_inode *di;
    int rc = frfs_fetch_inode(frfs_vol(in), in->ino, &di);

    if (rc < 0)
        return rc;
    memset(di, 0, sizeof(*di));
    di->mode = (u16)in->mode;
    di->nlink = (u16)in->nlink;
    di->uid = in->uid;
    di->gid = in->gid;
    di->size = in->size;
    di->blocks = in->blocks;
    di->atime = (u32)(in->atime / NSEC_PER_SEC);
    di->atime_nsec = (u32)(in->atime % NSEC_PER_SEC);
    di->mtime = (u32)(in->mtime / NSEC_PER_SEC);
    di->mtime_nsec = (u32)(in->mtime % NSEC_PER_SEC);
    di->ctime = (u32)(in->ctime / NSEC_PER_SEC);
    di->ctime_nsec = (u32)(in->ctime % NSEC_PER_SEC);
    di->flags = fi->flags;
    memcpy(di->direct, fi->direct, sizeof(fi->direct));
    di->indirect = fi->indirect;
    return frfs_store(frfs_vol(in), FRFS_ITABLE);
}

static struct vfs_inode *frfs_new_vfs_inode(struct vfs_super *sb, u32 ino)
{
    struct frfs_inode *fi = kmalloc_zeroed(sizeof(*fi));
    struct vfs_inode *in;

    if (!fi)
        return NULL;
    in = vfs_inode_create(sb);
    if (!in) {
        kfree(fi, sizeof(*fi));
        return NULL;
    }
    in->ino = ino;
    in->i_private = fi;
    in->i_ops = &frfs_inode_ops;
    in->i_fops = &vfs_file_ops;
    vfs_inode_hash(in, ino);
    return in;
}

/* The one in-memory inode for `ino`, read from disk on first use. Returns a new
 * reference in *out. */
static int frfs_iget(struct vfs_super *sb, u32 ino, struct vfs_inode **out)
{
    struct frfs_disk_inode *di;
    struct frfs_inode *fi;
    struct vfs_inode *in;
    int rc;

    *out = vfs_inode_find(sb, ino);
    if (*out)
        return 0;

    rc = frfs_fetch_inode(sb->s_private, ino, &di);
    if (rc < 0)
        return rc;
    in = frfs_new_vfs_inode(sb, ino);
    if (!in)
        return -ENOMEM;
    in->mode = di->mode;
    in->nlink = di->nlink;
    in->uid = di->uid;
    in->gid = di->gid;
    in->size = di->size;
    in->blocks = di->blocks;
    in->atime = frfs_time(di->atime, di->atime_nsec);
    in->mtime = frfs_time(di->mtime, di->mtime_nsec);
    in->ctime = frfs_time(di->ctime, di->ctime_nsec);
    fi = frfs_i(in);
    fi->flags = di->flags;
    memcpy(fi->direct, di->direct, sizeof(fi->direct));
    fi->indirect = di->indirect;
    *out = in;
    return 0;
}

/*
 * Allocate an inode. It starts with nlink 0 and is not on disk yet: the caller
 * sets nlink and stores it. Until then, dropping the reference undoes the
 * allocation, so that is all an error path has to do.
 */
static int frfs_alloc_inode(struct vfs_inode *dir, u32 mode, struct vfs_inode **out)
{
    struct vfs_super *sb = dir->i_sb;
    struct frfs_volume *vol = sb->s_private;
    struct vfs_inode *in;
    u32 ino;
    int rc = frfs_bitmap_alloc(&vol->inodes, &ino);

    if (rc < 0)
        return rc;
    in = frfs_new_vfs_inode(sb, ino);
    if (!in) {
        frfs_bitmap_free(&vol->inodes, ino);
        return -ENOMEM;
    }
    vfs_inode_init_owner(in, dir, mode);
    rc = frfs_bitmap_store(vol, &vol->inodes);
    if (rc < 0) {
        vfs_inode_put(in);
        return rc;
    }
    *out = in;
    return 0;
}

/* ------------------------------------------------------------- file blocks -- */

/*
 * Map file block `index` to a disk block. A hole gives *block = 0, unless
 * `fresh` is non-NULL: then a block is allocated, *fresh is set and the caller
 * must write the whole block and store the inode.
 */
static int frfs_bmap(struct vfs_inode *in, u32 index, u32 *block, bool *fresh)
{
    struct frfs_volume *vol = frfs_vol(in);
    struct frfs_inode *fi = frfs_i(in);
    bool indirect = index >= FRFS_NDIRECT;
    u32 *slot;
    int rc;

    *block = 0;
    if (fresh)
        *fresh = false;

    if (!indirect) {
        slot = &fi->direct[index];
    } else {
        u8 *data;

        index -= FRFS_NDIRECT;
        if (index >= FRFS_NINDIRECT)
            return -EFBIG;
        if (!fi->indirect) {
            u32 b;

            if (!fresh)
                return 0;
            rc = frfs_alloc_block(in, &b);
            if (rc < 0)
                return rc;
            frfs_fetch_zeroed(vol, FRFS_INDIRECT, b);
            rc = frfs_store(vol, FRFS_INDIRECT);
            if (rc < 0) {
                frfs_free_block(in, b);
                return rc;
            }
            fi->indirect = b;
        }
        rc = frfs_fetch(vol, FRFS_INDIRECT, fi->indirect, &data);
        if (rc < 0)
            return rc;
        slot = (u32 *)data + index;
    }

    if (!*slot && fresh) {
        u32 b;

        rc = frfs_alloc_block(in, &b);
        if (rc < 0)
            return rc;
        *slot = b;
        if (indirect) {
            rc = frfs_store(vol, FRFS_INDIRECT);
            if (rc < 0) {
                frfs_free_block(in, b);
                return rc;
            }
        }
        *fresh = true;
        *block = b;
        return 0;
    }
    if (*slot && (*slot < vol->data_block_start || *slot >= vol->total_blocks)) {
        klog(KLOG_ERROR, "corrupt volume: inode %u maps to block %u",
             in->ino, *slot);
        return -EIO;
    }
    *block = *slot;
    return 0;
}

/* Make file block `index` a hole. The caller stores the inode and then commits, in
 * that order. An indirect block stays, even if it is empty now. */
static int frfs_unmap(struct vfs_inode *in, u32 index)
{
    struct frfs_volume *vol = frfs_vol(in);
    struct frfs_inode *fi = frfs_i(in);
    u32 block;
    u8 *data;
    int rc = frfs_bmap(in, index, &block, NULL);

    if (rc < 0 || !block)
        return rc;
    if (index < FRFS_NDIRECT) {
        fi->direct[index] = 0;
    } else {
        rc = frfs_fetch(vol, FRFS_INDIRECT, fi->indirect, &data);
        if (rc < 0)
            return rc;
        ((u32 *)data)[index - FRFS_NDIRECT] = 0;
        rc = frfs_store(vol, FRFS_INDIRECT);
        if (rc < 0)
            return rc;
    }
    frfs_free_block(in, block);
    return 0;
}

/* Release every block from file block `keep` on. The caller stores the inode
 * and then commits, in that order. */
static int frfs_free_blocks_from(struct vfs_inode *in, u32 keep)
{
    struct frfs_volume *vol = frfs_vol(in);
    struct frfs_inode *fi = frfs_i(in);
    u32 first = keep > FRFS_NDIRECT ? keep - FRFS_NDIRECT : 0;
    bool changed = false;
    u32 *ptrs;
    u8 *data;
    int rc;

    for (u32 i = keep; i < FRFS_NDIRECT; i++) {
        if (fi->direct[i])
            frfs_free_block(in, fi->direct[i]);
        fi->direct[i] = 0;
    }

    if (!fi->indirect)
        return 0;
    rc = frfs_fetch(vol, FRFS_INDIRECT, fi->indirect, &data);
    if (rc < 0)
        return rc;
    ptrs = (u32 *)data;
    for (u32 i = first; i < FRFS_NINDIRECT; i++) {
        if (!ptrs[i])
            continue;
        frfs_free_block(in, ptrs[i]);
        ptrs[i] = 0;
        changed = true;
    }
    if (first == 0) {
        frfs_free_block(in, fi->indirect);
        fi->indirect = 0;
        return 0;
    }
    return changed ? frfs_store(vol, FRFS_INDIRECT) : 0;
}

static ssize_t frfs_read_data(struct vfs_inode *in, u64 off, void *buf,
                              size_t len)
{
    size_t done = 0;

    if (off >= in->size)
        return 0;
    if (len > in->size - off)
        len = (size_t)(in->size - off);

    while (done < len) {
        u64 pos = off + done;
        size_t within = (size_t)(pos % FRFS_BLOCK_SIZE);
        size_t n = FRFS_BLOCK_SIZE - within;
        u8 *data = NULL;
        u32 block;
        int rc;

        if (n > len - done)
            n = len - done;
        rc = frfs_bmap(in, (u32)(pos / FRFS_BLOCK_SIZE), &block, NULL);
        if (rc == 0 && block)
            rc = frfs_fetch(frfs_vol(in), FRFS_DATA, block, &data);
        if (rc < 0)
            return done ? (ssize_t)done : rc;
        if (data)
            memcpy((u8 *)buf + done, data + within, n);
        else
            memset((u8 *)buf + done, 0, n);      /* a hole reads as zeroes */
        done += n;
    }
    return (ssize_t)done;
}

/* Write file data, allocating blocks as needed, and store the inode. A failure
 * part-way reports the bytes that made it. Nothing is written later, so what the page
 * cache has of the file is only a copy for readers and mappings. */
static ssize_t frfs_write_data(struct vfs_inode *in, u64 off, const void *buf,
                               size_t len)
{
    struct frfs_volume *vol = frfs_vol(in);
    size_t done = 0;
    int rc = 0, src;

    if (off >= FRFS_MAX_SIZE)
        return -EFBIG;
    if (len > FRFS_MAX_SIZE - off)
        len = (size_t)(FRFS_MAX_SIZE - off);

    while (done < len) {
        u64 pos = off + done;
        size_t within = (size_t)(pos % FRFS_BLOCK_SIZE);
        size_t n = FRFS_BLOCK_SIZE - within;
        bool fresh;
        u32 block;
        u8 *data;

        if (n > len - done)
            n = len - done;
        rc = frfs_bmap(in, (u32)(pos / FRFS_BLOCK_SIZE), &block, &fresh);
        if (rc < 0)
            break;
        if (fresh || n == FRFS_BLOCK_SIZE)
            data = frfs_fetch_zeroed(vol, FRFS_DATA, block);
        else if ((rc = frfs_fetch(vol, FRFS_DATA, block, &data)) < 0)
            break;
        memcpy(data + within, (const u8 *)buf + done, n);
        rc = frfs_store(vol, FRFS_DATA);
        if (rc < 0)
            break;
        done += n;
    }

    pagecache_update(in, off, buf, done);
    vfs_touch(in);
    src = frfs_store_inode(in);
    if (src < 0)
        return src;
    return done ? (ssize_t)done : rc;
}

/* ------------------------------------------------------------- directories -- */

/* Where a directory record is. `de` points into the FRFS_DIR cache entry. */
struct frfs_slot {
    struct frfs_dirent *de;
    struct frfs_dirent *prev;    /* the record before it in the block, or NULL */
};

static u32 frfs_reclen(size_t name_len)
{
    return (u32)((sizeof(struct frfs_dirent) + name_len + 3) & ~(size_t)3);
}

static u32 frfs_dir_blocks(const struct vfs_inode *dir)
{
    return (u32)((dir->size + FRFS_BLOCK_SIZE - 1) / FRFS_BLOCK_SIZE);
}

static int frfs_dir_block(struct vfs_inode *dir, u32 index, u8 **data)
{
    u32 block;
    int rc = frfs_bmap(dir, index, &block, NULL);

    if (rc < 0)
        return rc;
    if (!block)
        return -EIO;             /* directories have no holes */
    return frfs_fetch(frfs_vol(dir), FRFS_DIR, block, data);
}

/* The record at `off` in a directory block, or NULL if it is malformed. */
static struct frfs_dirent *frfs_dirent_at(u8 *data, u32 off)
{
    struct frfs_dirent *de = (struct frfs_dirent *)(data + off);
    u32 room = FRFS_BLOCK_SIZE - off;

    if (room < sizeof(*de) || de->rec_len < sizeof(*de) ||
        de->rec_len > room || de->rec_len % 4 ||
        de->name_len > de->rec_len - sizeof(*de))
        return NULL;
    return de;
}

static int frfs_dir_find(struct vfs_inode *dir, const char *name,
                         struct frfs_slot *slot)
{
    size_t len = strlen(name);

    for (u32 index = 0; index < frfs_dir_blocks(dir); index++) {
        struct frfs_dirent *prev = NULL;
        u8 *data;
        int rc = frfs_dir_block(dir, index, &data);

        if (rc < 0)
            return rc;
        for (u32 off = 0; off < FRFS_BLOCK_SIZE;) {
            struct frfs_dirent *de = frfs_dirent_at(data, off);

            if (!de)
                return -EIO;
            if (de->ino && de->name_len == len && !memcmp(de->name, name, len)) {
                slot->de = de;
                slot->prev = prev;
                return 0;
            }
            prev = de;
            off += de->rec_len;
        }
    }
    return -ENOENT;
}

static void frfs_dirent_fill(struct frfs_dirent *de, const char *name, u32 ino,
                             u8 type)
{
    size_t len = strlen(name);

    de->ino = ino;
    de->name_len = (u8)len;
    de->type = type;
    memcpy(de->name, name, len);
}

/* Add a record, in the slack of an existing one or in a new block. */
static int frfs_dir_add(struct vfs_inode *dir, const char *name, u32 ino,
                        u8 type)
{
    struct frfs_volume *vol = frfs_vol(dir);
    u32 need = frfs_reclen(strlen(name));
    u32 blocks = frfs_dir_blocks(dir);
    struct frfs_dirent *de;
    u32 block;
    bool fresh;
    int rc;

    vfs_touch(dir);
    for (u32 index = 0; index < blocks; index++) {
        u8 *data;

        rc = frfs_dir_block(dir, index, &data);
        if (rc < 0)
            return rc;
        for (u32 off = 0; off < FRFS_BLOCK_SIZE; off += de->rec_len) {
            u32 used, room;

            de = frfs_dirent_at(data, off);
            if (!de)
                return -EIO;
            used = de->ino ? frfs_reclen(de->name_len) : 0;
            if (de->rec_len < used + need)
                continue;
            room = de->rec_len - used;
            if (used) {
                de->rec_len = (u16)used;
                de = (struct frfs_dirent *)((u8 *)de + used);
                de->rec_len = (u16)room;
            }
            frfs_dirent_fill(de, name, ino, type);
            rc = frfs_store(vol, FRFS_DIR);
            return rc < 0 ? rc : frfs_store_inode(dir);
        }
    }

    rc = frfs_bmap(dir, blocks, &block, &fresh);
    if (rc < 0)
        return rc;
    de = (struct frfs_dirent *)frfs_fetch_zeroed(vol, FRFS_DIR, block);
    de->rec_len = FRFS_BLOCK_SIZE;
    frfs_dirent_fill(de, name, ino, type);
    rc = frfs_store(vol, FRFS_DIR);
    if (rc < 0) {
        frfs_free_blocks_from(dir, blocks);
        return rc;
    }
    dir->size = (u64)(blocks + 1) * FRFS_BLOCK_SIZE;
    return frfs_store_inode(dir);
}

/* Remove a record by folding it into the one before it. */
static int frfs_dir_remove(struct vfs_inode *dir, const char *name)
{
    struct frfs_slot slot;
    int rc = frfs_dir_find(dir, name, &slot);

    if (rc < 0)
        return rc;
    if (slot.prev)
        slot.prev->rec_len = (u16)(slot.prev->rec_len + slot.de->rec_len);
    else
        slot.de->ino = 0;
    rc = frfs_store(frfs_vol(dir), FRFS_DIR);
    if (rc < 0)
        return rc;
    vfs_touch(dir);
    return frfs_store_inode(dir);
}

/* Point an existing record at another inode. */
static int frfs_dir_replace(struct vfs_inode *dir, const char *name, u32 ino,
                            u8 type)
{
    struct frfs_slot slot;
    int rc = frfs_dir_find(dir, name, &slot);

    if (rc < 0)
        return rc;
    slot.de->ino = ino;
    slot.de->type = type;
    rc = frfs_store(frfs_vol(dir), FRFS_DIR);
    if (rc < 0)
        return rc;
    vfs_touch(dir);
    return frfs_store_inode(dir);
}

/* 1 if the directory holds only "." and "..", 0 if not, or -errno. */
static int frfs_dir_empty(struct vfs_inode *dir)
{
    for (u32 index = 0; index < frfs_dir_blocks(dir); index++) {
        u8 *data;
        int rc = frfs_dir_block(dir, index, &data);

        if (rc < 0)
            return rc;
        for (u32 off = 0; off < FRFS_BLOCK_SIZE;) {
            struct frfs_dirent *de = frfs_dirent_at(data, off);

            if (!de)
                return -EIO;
            if (de->ino &&
                !(de->name_len == 1 && de->name[0] == '.') &&
                !(de->name_len == 2 && de->name[0] == '.' &&
                  de->name[1] == '.'))
                return 0;
            off += de->rec_len;
        }
    }
    return 1;
}

static u8 frfs_type_of(const struct vfs_inode *in)
{
    switch (in->mode & VFS_IFMT) {
    case VFS_IFDIR: return FRFS_FT_DIR;
    case VFS_IFLNK: return FRFS_FT_LNK;
    default:        return FRFS_FT_REG;
    }
}

/* A subdirectory's ".." is a link to its parent. The floor of 2 (its own name
 * and ".") keeps a wrong count on disk from ever freeing a live directory. */
static int frfs_drop_subdir(struct vfs_inode *dir)
{
    if (dir->nlink > 2)
        dir->nlink--;
    return frfs_store_inode(dir);
}

/* Take one name away from `in`, whose record is already gone. Its storage goes
 * with the last reference (frfs_iput). */
static int frfs_drop_name(struct vfs_inode *dir, struct vfs_inode *in)
{
    int rc = 0;

    if (frfs_is_dir(in)) {
        in->nlink = 0;
        rc = frfs_drop_subdir(dir);
    } else if (in->nlink) {
        in->nlink--;
    }
    vfs_touch_ctime(in);
    return rc < 0 ? rc : frfs_store_inode(in);
}

/* --------------------------------------------------------------- inode ops -- */

static int frfs_lookup(struct vfs_inode *dir, const char *name,
                       struct vfs_inode **out)
{
    struct frfs_slot slot;
    int rc = frfs_dir_find(dir, name, &slot);

    return rc < 0 ? rc : frfs_iget(dir->i_sb, slot.de->ino, out);
}

/* Give a new inode its first name. Consumes the reference on failure, which
 * releases the inode and any blocks it got. */
static int frfs_link_new(struct vfs_inode *dir, const char *name,
                         struct vfs_inode *in, u32 nlink)
{
    int rc;

    in->nlink = nlink;
    rc = frfs_store_inode(in);
    if (rc == 0)
        rc = frfs_dir_add(dir, name, in->ino, frfs_type_of(in));
    if (rc < 0) {
        in->nlink = 0;
        vfs_inode_put(in);
        return rc;
    }
    return 0;
}

static int frfs_create(struct vfs_inode *dir, const char *name, u32 mode,
                       struct vfs_inode **out)
{
    struct vfs_inode *in;
    int rc = frfs_alloc_inode(dir, VFS_IFREG | (mode & 07777), &in);

    if (rc < 0)
        return rc;
    rc = frfs_link_new(dir, name, in, 1);
    if (rc < 0)
        return rc;
    *out = in;
    return frfs_commit(frfs_vol(dir));
}

static int frfs_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    struct frfs_volume *vol = frfs_vol(dir);
    struct vfs_inode *in;
    int rc = frfs_alloc_inode(dir, VFS_IFDIR | (mode & 07777), &in);

    if (rc < 0)
        return rc;
    rc = frfs_dir_add(in, ".", in->ino, FRFS_FT_DIR);
    if (rc == 0)
        rc = frfs_dir_add(in, "..", dir->ino, FRFS_FT_DIR);
    if (rc < 0) {
        vfs_inode_put(in);
        return rc;
    }
    rc = frfs_link_new(dir, name, in, 2);
    if (rc < 0)
        return rc;
    vfs_inode_put(in);
    dir->nlink++;
    rc = frfs_store_inode(dir);
    return rc < 0 ? rc : frfs_commit(vol);
}

static int frfs_symlink(struct vfs_inode *dir, const char *name,
                        const char *target)
{
    size_t len = strlen(target);
    struct vfs_inode *in;
    ssize_t n;
    int rc = frfs_alloc_inode(dir, VFS_IFLNK | 0777, &in);

    if (rc < 0)
        return rc;
    n = frfs_write_data(in, 0, target, len);
    if (n != (ssize_t)len) {
        vfs_inode_put(in);
        return n < 0 ? (int)n : -ENOSPC;
    }
    rc = frfs_link_new(dir, name, in, 1);
    if (rc < 0)
        return rc;
    vfs_inode_put(in);
    return frfs_commit(frfs_vol(dir));
}

static int frfs_link(struct vfs_inode *dir, const char *name,
                     struct vfs_inode *target)
{
    int rc;

    if (target->nlink >= 0xffff)
        return -EMLINK;
    target->nlink++;
    vfs_touch_ctime(target);
    rc = frfs_store_inode(target);
    if (rc == 0)
        rc = frfs_dir_add(dir, name, target->ino, frfs_type_of(target));
    if (rc < 0) {
        target->nlink--;
        frfs_store_inode(target);
        return rc;
    }
    return frfs_commit(frfs_vol(dir));
}

static int frfs_unlink(struct vfs_inode *dir, const char *name)
{
    struct vfs_inode *in;
    int rc = frfs_lookup(dir, name, &in);

    if (rc < 0)
        return rc;
    rc = frfs_dir_remove(dir, name);
    if (rc == 0)
        rc = frfs_drop_name(dir, in);
    if (rc == 0)
        rc = frfs_commit(frfs_vol(dir));
    vfs_inode_put(in);
    return rc;
}

static int frfs_rmdir(struct vfs_inode *dir, const char *name)
{
    struct vfs_inode *in;
    int rc = frfs_lookup(dir, name, &in);

    if (rc < 0)
        return rc;
    rc = frfs_dir_empty(in);
    vfs_inode_put(in);
    if (rc < 0)
        return rc;
    return rc ? frfs_unlink(dir, name) : -ENOTEMPTY;
}

/* The new name is in place before the old one goes, so a crash in between
 * leaves the file with two names rather than none. */
static int frfs_rename(struct vfs_inode *odir, const char *oname,
                       struct vfs_inode *ndir, const char *nname)
{
    struct vfs_inode *in, *victim = NULL;
    int rc = frfs_lookup(odir, oname, &in);

    if (rc < 0)
        return rc;
    rc = frfs_lookup(ndir, nname, &victim);
    if (rc == 0) {
        if (frfs_is_dir(victim)) {
            rc = frfs_dir_empty(victim);
            if (rc <= 0) {
                rc = rc < 0 ? rc : -ENOTEMPTY;
                goto out;
            }
        }
        rc = frfs_dir_replace(ndir, nname, in->ino, frfs_type_of(in));
        if (rc == 0)
            rc = frfs_drop_name(ndir, victim);
    } else if (rc == -ENOENT) {
        rc = frfs_dir_add(ndir, nname, in->ino, frfs_type_of(in));
    }
    if (rc < 0)
        goto out;

    if (frfs_is_dir(in) && odir != ndir) {
        ndir->nlink++;
        rc = frfs_store_inode(ndir);
        if (rc == 0)
            rc = frfs_dir_replace(in, "..", ndir->ino, FRFS_FT_DIR);
        if (rc == 0)
            rc = frfs_drop_subdir(odir);
        if (rc < 0)
            goto out;
    }
    rc = frfs_dir_remove(odir, oname);
    vfs_touch_ctime(in);
    if (rc == 0)
        rc = frfs_store_inode(in);
    if (rc == 0)
        rc = frfs_commit(frfs_vol(odir));
out:
    vfs_inode_put(victim);
    vfs_inode_put(in);
    return rc;
}

static ssize_t frfs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    return frfs_read_data(in, 0, buf, cap);
}

static ssize_t frfs_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    return pagecache_read(in, off, buf, len);
}

static int frfs_read_pages(struct vfs_inode *in, struct cached_page **pages, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        ssize_t n = frfs_read_data(in, pages[i]->index << PAGE_SHIFT, pages[i]->data,
                                   PAGE_SIZE);

        if (n < 0)
            return (int)n;
        memset(pages[i]->data + n, 0, PAGE_SIZE - (size_t)n);
    }
    return 0;
}

/* Only pages of mappings get here. Their blocks are there already. */
static int frfs_write_pages(struct vfs_inode *in, struct cached_page **pages, u32 count)
{
    struct frfs_volume *vol = frfs_vol(in);

    for (u32 i = 0; i < count; i++) {
        u32 block;
        int rc = frfs_bmap(in, (u32)pages[i]->index, &block, NULL);

        if (rc == 0 && block) {
            memcpy(frfs_fetch_zeroed(vol, FRFS_DATA, block), pages[i]->data, PAGE_SIZE);
            rc = frfs_store(vol, FRFS_DATA);
        }
        if (rc < 0)
            return rc;
    }
    return 0;
}

static ssize_t frfs_write(struct vfs_inode *in, u64 off, const void *buf,
                          size_t len)
{
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    return frfs_write_data(in, off, buf, len);
}

/* Zero part of one block. A hole stays one. */
static int frfs_zero_part(struct vfs_inode *in, u32 index, size_t from, size_t len)
{
    struct frfs_volume *vol = frfs_vol(in);
    u32 block;
    u8 *data;
    int rc = frfs_bmap(in, index, &block, NULL);

    if (rc < 0 || !block)
        return rc;
    rc = frfs_fetch(vol, FRFS_DATA, block, &data);
    if (rc < 0)
        return rc;
    memset(data + from, 0, len);
    return frfs_store(vol, FRFS_DATA);
}

/* Give a block of the file its storage, zeroed if it is new. */
static int frfs_reserve(struct vfs_inode *in, u32 index)
{
    bool fresh;
    u32 block;
    int rc = frfs_bmap(in, index, &block, &fresh);

    if (rc < 0 || !fresh)
        return rc;
    frfs_fetch_zeroed(frfs_vol(in), FRFS_DATA, block);
    return frfs_store(frfs_vol(in), FRFS_DATA);
}

static int frfs_make_writable(struct vfs_inode *in, struct cached_page *page)
{
    int rc = frfs_reserve(in, (u32)page->index);

    if (rc < 0)
        return rc;
    vfs_touch(in);
    rc = frfs_store_inode(in);
    return rc < 0 ? rc : frfs_commit(frfs_vol(in));
}

static int frfs_fallocate(struct vfs_inode *in, u32 mode, u64 off, u64 len)
{
    bool punch = mode & FALLOC_FL_PUNCH_HOLE;
    u64 end = off + len;
    int rc = 0, src;

    if (end > FRFS_MAX_SIZE) {
        if (!punch)
            return -EFBIG;
        end = FRFS_MAX_SIZE;
    }
    if (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
        rc = pagecache_zero(in, off, MIN(end, in->size));
    for (u64 pos = off; rc == 0 && pos < end;) {
        u32 index = (u32)(pos / FRFS_BLOCK_SIZE);
        size_t from = (size_t)(pos % FRFS_BLOCK_SIZE);
        size_t n = (size_t)MIN(end - pos, (u64)(FRFS_BLOCK_SIZE - from));

        if (punch && n == FRFS_BLOCK_SIZE)
            rc = frfs_unmap(in, index);
        else if (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
            rc = frfs_zero_part(in, index, from, n);
        if (rc == 0 && !punch)
            rc = frfs_reserve(in, index);
        pos += n;
    }

    /* Storage that was reserved before the volume was full stays reserved. */
    if (rc == 0 && !(mode & FALLOC_FL_KEEP_SIZE) && end > in->size)
        pagecache_resize(in, end);
    vfs_touch(in);
    src = frfs_store_inode(in);
    if (src == 0)
        src = frfs_commit(frfs_vol(in));
    return rc < 0 ? rc : src;
}

static int frfs_truncate(struct vfs_inode *in, u64 size)
{
    bool shrink = size < in->size;
    int rc;

    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    if (size > FRFS_MAX_SIZE)
        return -EFBIG;

    /* That zeroes the rest of the last block too. */
    rc = pagecache_resize(in, size);
    if (rc == 0)
        rc = pagecache_write(in);
    if (rc == 0 && shrink)
        rc = frfs_free_blocks_from(in, (u32)((size + FRFS_BLOCK_SIZE - 1) /
                                             FRFS_BLOCK_SIZE));
    if (rc < 0)
        return rc;
    vfs_touch(in);
    rc = frfs_store_inode(in);
    return rc < 0 ? rc : frfs_commit(frfs_vol(in));
}

/* The cookie is a byte offset. Entries can be folded away between two calls,
 * so walk from the start of the block instead of trusting it to be a record. */
static int frfs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                        size_t cap)
{
    u32 index = (u32)(*pos / FRFS_BLOCK_SIZE);
    u32 from = (u32)(*pos % FRFS_BLOCK_SIZE);

    for (; index < frfs_dir_blocks(dir); index++, from = 0) {
        u8 *data;
        int rc = frfs_dir_block(dir, index, &data);

        if (rc < 0)
            return rc;
        for (u32 off = 0; off < FRFS_BLOCK_SIZE;) {
            struct frfs_dirent *de = frfs_dirent_at(data, off);
            u32 next;

            if (!de)
                return -EIO;
            next = off + de->rec_len;
            if (off < from || !de->ino) {
                off = next;
                continue;
            }
            if (sizeof(*out) + (size_t)de->name_len + 1 > cap)
                return -EINVAL;
            *pos = (u64)index * FRFS_BLOCK_SIZE + next;
            out->d_ino = de->ino;
            out->d_off = (s64)*pos;
            out->d_reclen = (u16)(sizeof(*out) + de->name_len);
            out->d_type = de->type == FRFS_FT_DIR ? 4      /* DT_DIR */
                        : de->type == FRFS_FT_LNK ? 10     /* DT_LNK */
                        : 8;                               /* DT_REG */
            out->d_namlen = de->name_len;
            memcpy(out->d_name, de->name, de->name_len);
            out->d_name[de->name_len] = '\0';
            return 1;
        }
    }
    return 0;
}

static int frfs_fsync(struct vfs_inode *in)
{
    struct frfs_volume *vol = frfs_vol(in);
    int rc = pagecache_write_super(in->i_sb);

    if (rc == 0)
        rc = frfs_commit(vol);
    if (rc < 0)
        return rc;
    return block_flush(vol->dev) < 0 ? -EIO : 0;
}

/* The last reference is gone. With no name left either, so is the file. */
static void frfs_iput(struct vfs_inode *in)
{
    struct frfs_volume *vol = frfs_vol(in);

    if (in->nlink == 0) {
        int rc = frfs_free_blocks_from(in, 0);

        if (rc == 0) {
            in->mode = 0;
            in->size = 0;
            rc = frfs_store_inode(in);
        }
        if (rc == 0) {
            frfs_bitmap_free(&vol->inodes, in->ino);
            rc = frfs_commit(vol);
        }
        if (rc < 0)
            klog(KLOG_ERROR, "could not release inode %u: %d", in->ino, rc);
    }
    kfree(in->i_private, sizeof(struct frfs_inode));
    in->i_private = NULL;
}

static int frfs_attributes_changed(struct vfs_inode *in, u32 changed)
{
    (void)changed;              /* an inode is stored as a whole */
    return frfs_store_inode(in);
}

static const struct inode_ops frfs_inode_ops = {
    .lookup   = frfs_lookup,
    .create   = frfs_create,
    .mkdir    = frfs_mkdir,
    .rmdir    = frfs_rmdir,
    .unlink   = frfs_unlink,
    .rename   = frfs_rename,
    .symlink  = frfs_symlink,
    .link     = frfs_link,
    .readlink = frfs_readlink,
    .read     = frfs_read,
    .write    = frfs_write,
    .read_pages = frfs_read_pages,
    .write_pages = frfs_write_pages,
    .make_writable = frfs_make_writable,
    .truncate = frfs_truncate,
    .store    = frfs_attributes_changed,
    .fallocate = frfs_fallocate,
    .readdir  = frfs_readdir,
    .fsync    = frfs_fsync,
    .iput     = frfs_iput,
};

/* ------------------------------------------------------------------- mount -- */

static bool frfs_geometry_ok(const struct frfs_superblock *s,
                             const struct block_device *dev)
{
    u32 table_blocks = (s->inode_count + FRFS_INODES_PER_BLOCK - 1) /
                       FRFS_INODES_PER_BLOCK;

    return s->version == FRFS_VERSION && s->block_size == FRFS_BLOCK_SIZE &&
           s->inode_size == sizeof(struct frfs_disk_inode) &&
           s->total_blocks <= FRFS_BITMAP_BITS &&
           s->total_blocks <= dev->sectors / FRFS_SECTORS &&
           s->inode_count <= FRFS_BITMAP_BITS &&
           s->root_inode && s->root_inode < s->inode_count &&
           s->inode_bitmap_block && s->block_bitmap_block &&
           s->inode_table_block && s->data_block_start < s->total_blocks &&
           s->inode_table_block + table_blocks <= s->data_block_start;
}

/* Read the superblock of `dev`. Returns -EINVAL if it is not an FrFS volume that this
 * driver knows. */
static int frfs_read_super(struct block_device *dev, struct frfs_superblock *s)
{
    u8 sector[BLOCK_SECTOR_SIZE];
    int rc = block_read(dev, 0, 1, sector);

    if (rc < 0)
        return rc;
    memcpy(s, sector, sizeof(*s));
    if (s->magic != FRFS_MAGIC)
        return -EINVAL;
    if (frfs_geometry_ok(s, dev))
        return 0;
    klog(KLOG_WARN, "%s: unsupported FrFS image (version %u, block %u, "
         "inode %u, %u blocks)", dev->name, s->version, s->block_size,
         s->inode_size, s->total_blocks);
    return -EINVAL;
}

static void frfs_free_volume(struct frfs_volume *vol)
{
    if (!vol)
        return;
    for (int role = 0; role < FRFS_ROLES; role++)
        kfree(vol->cache[role].data, FRFS_BLOCK_SIZE);
    kfree(vol->inodes.bits, FRFS_BLOCK_SIZE);
    kfree(vol->blocks.bits, FRFS_BLOCK_SIZE);
    kfree(vol, sizeof(*vol));
}

static int frfs_load_bitmap(struct frfs_volume *vol, struct frfs_bitmap *bm,
                            u32 block, u32 first, u32 limit)
{
    bm->block = block;
    bm->first = first;
    bm->hint = first;
    bm->limit = limit;
    bm->bits = kmalloc(FRFS_BLOCK_SIZE);
    return bm->bits ? frfs_read_raw(vol, block, bm->bits) : -ENOMEM;
}

static int frfs_open_volume(struct block_device *dev, struct frfs_volume **out)
{
    struct frfs_superblock s;
    struct frfs_volume *vol;
    int rc = frfs_read_super(dev, &s);

    if (rc < 0)
        return rc;
    vol = kmalloc_zeroed(sizeof(*vol));
    if (!vol)
        return -ENOMEM;
    vol->dev = dev;
    vol->total_blocks = s.total_blocks;
    vol->inode_count = s.inode_count;
    vol->inode_table_block = s.inode_table_block;
    vol->data_block_start = s.data_block_start;
    vol->root_ino = s.root_inode;
    for (int role = 0; role < FRFS_ROLES && rc == 0; role++) {
        vol->cache[role].data = kmalloc(FRFS_BLOCK_SIZE);
        if (!vol->cache[role].data)
            rc = -ENOMEM;
    }
    if (rc == 0)
        rc = frfs_load_bitmap(vol, &vol->inodes, s.inode_bitmap_block, 1,
                              s.inode_count);
    if (rc == 0)
        rc = frfs_load_bitmap(vol, &vol->blocks, s.block_bitmap_block,
                              s.data_block_start, s.total_blocks);
    if (rc < 0) {
        frfs_free_volume(vol);
        return rc;
    }
    klog(KLOG_INFO, "%s: %u blocks of %u bytes, %u inodes, root %u",
         dev->name, s.total_blocks, s.block_size, s.inode_count, s.root_inode);
    *out = vol;
    return 0;
}

/* Release files that were unlinked but still open when the system went down. */
static void frfs_reclaim_orphans(struct vfs_super *sb)
{
    struct frfs_volume *vol = sb->s_private;
    u32 count = 0;

    for (u32 ino = 1; ino < vol->inode_count; ino++) {
        struct frfs_disk_inode *di;
        struct vfs_inode *in;

        if (!frfs_bitmap_test(&vol->inodes, ino))
            continue;
        if (frfs_fetch_inode(vol, ino, &di) < 0)
            return;
        if (di->nlink || frfs_iget(sb, ino, &in) < 0)
            continue;
        vfs_inode_put(in);
        count++;
    }
    if (count)
        klog(KLOG_WARN, "reclaimed %u unlinked inode(s) left by an unclean "
             "shutdown", count);
}

/* Every operation writes what it changes, except for changes to mapped files. */
static int frfs_stop(struct vfs_super *sb)
{
    int rc = pagecache_write_super(sb);

    return rc < 0 ? rc : block_flush(((struct frfs_volume *)sb->s_private)->dev);
}

static int frfs_statfs(struct vfs_super *sb, struct statfs *out)
{
    const struct frfs_volume *vol = sb->s_private;

    out->f_blocks = vol->total_blocks - vol->data_block_start;
    out->f_bfree = out->f_bavail = frfs_bitmap_count_free(&vol->blocks);
    out->f_files = vol->inode_count - 1;
    out->f_ffree = frfs_bitmap_count_free(&vol->inodes);
    return 0;
}

static void frfs_release(struct vfs_super *sb)
{
    frfs_free_volume(sb->s_private);
    kfree(sb, sizeof(*sb));
}

static const struct super_ops frfs_super_ops = {
    .writeback = pagecache_write_super,
    .stop = frfs_stop,
    .statfs = frfs_statfs,
    .release = frfs_release,
};

static int frfs_mount(const struct vfs_source *source, struct vfs_super **out)
{
    struct frfs_volume *vol = NULL;
    struct vfs_super *sb = kmalloc_zeroed(sizeof(*sb));
    struct vfs_inode *root = NULL;
    int rc = sb ? frfs_open_volume(source->dev, &vol) : -ENOMEM;

    if (rc < 0)
        goto fail;
    sb->s_magic = FRFS_MAGIC;
    sb->s_blocksize = FRFS_BLOCK_SIZE;
    sb->s_name = "frfs";
    sb->s_private = vol;
    sb->s_ops = &frfs_super_ops;
    vfs_super_init(sb);

    rc = frfs_iget(sb, vol->root_ino, &root);
    if (rc < 0)
        goto fail;
    if (!frfs_is_dir(root) || !root->nlink) {
        klog(KLOG_ERROR, "corrupt volume: root inode %u is not a directory",
             vol->root_ino);
        /* Not through frfs_iput: an nlink of 0 would make it free the inode. */
        root->nlink = 1;
        rc = -EIO;
        goto fail;
    }
    sb->s_root_inode = root;
    if (!source->read_only)
        frfs_reclaim_orphans(sb);
    *out = sb;
    return 0;

fail:
    vfs_inode_put(root);
    frfs_free_volume(vol);
    kfree(sb, sizeof(*sb));
    return rc;
}

static struct fs_type frfs_type = {
    .owner = THIS_MODULE,
    .name = "frfs",
    .flags = VFS_ON_DEVICE,
    .mount = frfs_mount,
};

static int frfs_init(void)
{
    return vfs_register_type(&frfs_type);
}

static void frfs_exit(void)
{
    vfs_unregister_type(&frfs_type);
}

fs_initcall(frfs_init);
module_exit(frfs_exit);

MODULE_DESCRIPTION("FrFS, the first filesystem of Fr OS");
