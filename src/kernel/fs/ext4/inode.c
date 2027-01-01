/*
 * inode.c - inodes, in memory and on the disk.
 *
 * An inode exists once in memory, so every name and descriptor sees the same one. It
 * is released on the disk when the last reference goes and it has no name left.
 *
 * Until then a file without a name is on the orphan list, which begins in the
 * superblock and goes on in the dtime of each inode. The same list has files that are
 * being truncated. Whatever is on it after a crash is brought to an end when the
 * volume is mounted.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* ------------------------------------------------------------------ times -- */

/* The second half of a time: two more bits of seconds, and 30 of nanoseconds. */
#define TIME_EPOCH_MASK 3u
#define TIME_NSEC_SHIFT 2

static u64 time_decode(u32 seconds, u32 extra)
{
    s64 s = (s64)(s32)seconds + ((s64)(extra & TIME_EPOCH_MASK) << 32);

    return s < 0 ? 0 : (u64)s * NSEC_PER_SEC + (extra >> TIME_NSEC_SHIFT);
}

static void time_encode(u64 ns, u32 *seconds, u32 *extra)
{
    s64 s = (s64)(ns / NSEC_PER_SEC);

    *seconds = (u32)s;
    *extra = (u32)((s - (s32)s) >> 32) & TIME_EPOCH_MASK;
    *extra |= (u32)(ns % NSEC_PER_SEC) << TIME_NSEC_SHIFT;
}

/* --------------------------------------------------------------- the disk -- */

/* Whether the inode on the disk is long enough to have a field. */
#define HAS_FIELD(vol, raw, field)                                             \
    ((vol)->inode_size > EXT4_OLD_INODE_SIZE &&                                \
     EXT4_OLD_INODE_SIZE + (raw)->extra_isize >=                               \
         offsetof(struct ext4_disk_inode, field) + sizeof((raw)->field))

static u32 inode_csum(const struct ext4_volume *vol, const struct ext4_inode *ei,
                      struct ext4_disk_inode *raw)
{
    u16 lo = raw->checksum_lo, hi = 0;
    bool wide = HAS_FIELD(vol, raw, checksum_hi);
    u32 csum;

    raw->checksum_lo = 0;
    if (wide) {
        hi = raw->checksum_hi;
        raw->checksum_hi = 0;
    }
    csum = crc32c(ei->csum_seed, raw, vol->inode_size);
    raw->checksum_lo = lo;
    if (wide)
        raw->checksum_hi = hi;
    return wide ? csum : (u16)csum;
}

static int inode_read(struct ext4_volume *vol, u32 ino, struct buffer **b,
                      struct ext4_disk_inode **raw)
{
    u32 offset;
    u64 block;
    int rc = ext4_inode_place(vol, ino, &block, &offset);

    if (rc < 0)
        return rc;
    rc = buffer_read(&vol->cache, block, b);
    if (rc < 0)
        return rc;
    *raw = (struct ext4_disk_inode *)((*b)->data + offset);
    return 0;
}

static void inode_seed(const struct ext4_volume *vol, struct ext4_inode *ei)
{
    u32 seed = crc32c(vol->csum_seed, &ei->vfs->ino, sizeof(ei->vfs->ino));

    ei->csum_seed = crc32c(seed, &ei->generation, sizeof(ei->generation));
}

int ext4_store(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    struct ext4_disk_inode *raw;
    u32 extra_atime, extra_mtime, extra_ctime, extra_crtime;
    u64 blocks = in->blocks;
    struct buffer *b;
    int rc = inode_read(vol, in->ino, &b, &raw);

    if (rc < 0)
        return ext4_fail(vol, rc, "could not store inode", in->ino);
    if (ei->fresh) {
        memset(raw, 0, vol->inode_size);
        if (vol->inode_size > EXT4_OLD_INODE_SIZE)
            raw->extra_isize = vol->extra_isize;
        ei->fresh = false;
    }
    raw->mode = (u16)in->mode;
    raw->uid_lo = (u16)in->uid;
    raw->uid_hi = (u16)(in->uid >> 16);
    raw->gid_lo = (u16)in->gid;
    raw->gid_hi = (u16)(in->gid >> 16);
    raw->size_lo = (u32)in->size;
    raw->size_hi = (u32)(in->size >> 32);
    raw->links_count = (u16)in->nlink;
    raw->dtime = ei->next_orphan;

    /* Counted in sectors, unless that does not fit. */
    ei->flags &= ~EXT4_FL_HUGE_FILE;
    if (blocks >> 48) {
        ei->flags |= EXT4_FL_HUGE_FILE;
        blocks /= vol->cache.sectors;
    }
    raw->blocks_lo = (u32)blocks;
    raw->blocks_hi = (u16)(blocks >> 32);
    raw->flags = ei->flags;
    raw->generation = ei->generation;
    raw->file_acl_lo = (u32)ei->xattr_block;
    raw->file_acl_hi = (u16)(ei->xattr_block >> 32);
    memcpy(raw->block, ei->block, sizeof(ei->block));

    time_encode(in->atime, &raw->atime, &extra_atime);
    time_encode(in->mtime, &raw->mtime, &extra_mtime);
    time_encode(in->ctime, &raw->ctime, &extra_ctime);
    if (HAS_FIELD(vol, raw, atime_extra)) {
        raw->atime_extra = extra_atime;
        raw->mtime_extra = extra_mtime;
        raw->ctime_extra = extra_ctime;
    }
    if (HAS_FIELD(vol, raw, crtime_extra)) {
        time_encode(ei->crtime, &raw->crtime, &extra_crtime);
        raw->crtime_extra = extra_crtime;
    }

    if (vol->csum) {
        u32 csum = inode_csum(vol, ei, raw);

        raw->checksum_lo = (u16)csum;
        if (HAS_FIELD(vol, raw, checksum_hi))
            raw->checksum_hi = (u16)(csum >> 16);
    }
    ext4_dirty(vol, b);
    buffer_release(&vol->cache, b);
    return 0;
}

int ext4_store_inode(struct vfs_inode *in, u32 changed)
{
    int rc = ext4_begin(ext4_vol(in));

    (void)changed;              /* an inode is stored as a whole */
    return rc < 0 ? rc : ext4_end(ext4_vol(in), ext4_store(in));
}

/* ----------------------------------------------------------------- memory -- */

static struct list_head *inode_bucket(struct ext4_volume *vol, u32 ino)
{
    return &vol->inode_hash[ino % EXT4_INODE_BUCKETS];
}

static struct vfs_inode *inode_create(struct vfs_super *sb, u32 ino)
{
    struct ext4_inode *ei = kmalloc_zeroed(sizeof(*ei));
    struct vfs_inode *in;

    if (!ei)
        return NULL;
    in = vfs_inode_create(sb);
    if (!in) {
        kfree(ei, sizeof(*ei));
        return NULL;
    }
    in->ino = ino;
    in->i_private = ei;
    in->i_ops = &ext4_inode_ops;
    in->i_fops = &vfs_file_ops;
    ei->vfs = in;
    list_init(&ei->orphan);
    list_add(&ei->hash, inode_bucket(sb->s_private, ino));
    return in;
}

/* Take it out of memory, and leave the disk alone. */
static void inode_destroy(struct vfs_inode *in)
{
    struct ext4_inode *ei = ext4_i(in);

    list_del(&ei->hash);
    list_del(&ei->orphan);
    kfree(ei, sizeof(*ei));
    in->i_private = NULL;
}

static void inode_load(struct vfs_inode *in, const struct ext4_disk_inode *raw)
{
    const struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    bool times = HAS_FIELD(vol, raw, atime_extra);

    in->mode = raw->mode;
    in->nlink = raw->links_count;
    in->uid = raw->uid_lo | (u32)raw->uid_hi << 16;
    in->gid = raw->gid_lo | (u32)raw->gid_hi << 16;
    in->size = ext4_join(raw->size_lo, raw->size_hi);
    in->blocks = ext4_join(raw->blocks_lo, raw->blocks_hi);
    if (raw->flags & EXT4_FL_HUGE_FILE)
        in->blocks *= vol->cache.sectors;
    in->atime = time_decode(raw->atime, times ? raw->atime_extra : 0);
    in->mtime = time_decode(raw->mtime, times ? raw->mtime_extra : 0);
    in->ctime = time_decode(raw->ctime, times ? raw->ctime_extra : 0);
    if (HAS_FIELD(vol, raw, crtime_extra))
        ei->crtime = time_decode(raw->crtime, raw->crtime_extra);
    ei->flags = raw->flags;
    ei->xattr_block = ext4_join(raw->file_acl_lo, raw->file_acl_hi);
    ei->next_orphan = raw->links_count ? 0 : raw->dtime;
    memcpy(ei->block, raw->block, sizeof(ei->block));

    switch (raw->mode & VFS_IFMT) {
    case VFS_IFREG:
    case VFS_IFDIR:
    case VFS_IFLNK:
        break;
    default:
        /* A device has its number here, in one of two formats. Nothing can open it. */
        in->rdev = raw->block[0] ? raw->block[0] : raw->block[1];
        in->i_fops = NULL;
    }
}

int ext4_iget(struct vfs_super *sb, u32 ino, struct vfs_inode **out)
{
    struct ext4_volume *vol = sb->s_private;
    struct list_head *bucket = inode_bucket(vol, ino);
    struct ext4_disk_inode *raw;
    struct ext4_inode *ei;
    struct vfs_inode *in;
    struct buffer *b;
    int rc;

    list_for_each_entry(ei, bucket, hash) {
        if (ei->vfs->ino == ino) {
            *out = vfs_inode_get(ei->vfs);
            return 0;
        }
    }

    rc = inode_read(vol, ino, &b, &raw);
    if (rc < 0)
        return rc;
    in = inode_create(sb, ino);
    if (!in) {
        buffer_release(&vol->cache, b);
        return -ENOMEM;
    }
    ei = ext4_i(in);
    ei->generation = raw->generation;
    inode_seed(vol, ei);
    if (vol->csum) {
        u32 csum = raw->checksum_lo;

        if (HAS_FIELD(vol, raw, checksum_hi))
            csum |= (u32)raw->checksum_hi << 16;
        if (csum != inode_csum(vol, ei, raw)) {
            klog(KLOG_ERROR, "%s: wrong checksum of inode %u", vol->dev->name, ino);
            rc = -EIO;
        }
    }
    if (rc == 0)
        inode_load(in, raw);
    else
        in->nlink = 1;                  /* so that nothing is released */
    buffer_release(&vol->cache, b);
    if (rc < 0) {
        vfs_inode_put(in);
        return rc;
    }
    *out = in;
    return 0;
}

/*
 * Allocate an inode. It has no name yet, so that dropping the reference releases it
 * again, which is all an error path has to do. Inside an operation.
 */
int ext4_new_inode(struct vfs_inode *dir, u32 mode, struct vfs_inode **out)
{
    static u32 generation;
    struct ext4_volume *vol = ext4_vol(dir);
    struct vfs_inode *in;
    struct ext4_inode *ei;
    u32 ino;
    int rc = ext4_alloc_ino(vol, dir, (mode & VFS_IFMT) == VFS_IFDIR, &ino);

    if (rc < 0)
        return rc;
    in = inode_create(dir->i_sb, ino);
    if (!in) {
        ext4_free_ino(vol, ino, (mode & VFS_IFMT) == VFS_IFDIR);
        return -ENOMEM;
    }
    in->mode = mode;
    ei = ext4_i(in);
    ei->fresh = true;
    ei->crtime = in->ctime;
    /* Different for every use of an inode number. */
    ei->generation = (u32)(in->ctime / 1000) + ++generation;
    inode_seed(vol, ei);
    ext4_extents_init(in);
    *out = in;
    return 0;
}

/* ------------------------------------------------------------ the orphans -- */

int ext4_orphan_add(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);

    if (!list_empty(&ei->orphan))
        return 0;
    ei->next_orphan = vol->super->last_orphan;
    vol->super->last_orphan = in->ino;
    list_add(&ei->orphan, &vol->orphans);
    ext4_dirty(vol, vol->super_buf);
    return ext4_store(in);
}

int ext4_orphan_remove(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    u32 next = ei->next_orphan;
    int rc = 0;

    if (list_empty(&ei->orphan))
        return 0;
    if (ei->orphan.prev == &vol->orphans) {
        vol->super->last_orphan = next;
        ext4_dirty(vol, vol->super_buf);
    } else {
        struct ext4_inode *newer = list_entry(ei->orphan.prev, struct ext4_inode, orphan);

        newer->next_orphan = next;
        rc = ext4_store(newer->vfs);
    }
    list_del_init(&ei->orphan);
    ei->next_orphan = 0;
    return rc < 0 ? rc : ext4_store(in);
}

/* Finish what was under way with an inode when the system went down. */
static int orphan_finish(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    int rc = 0;

    if (in->nlink) {
        rc = ext4_truncate(in, in->size);
        if (rc == 0)
            rc = ext4_begin(vol);
        if (rc == 0)
            rc = ext4_end(vol, ext4_orphan_remove(in));
    }
    vfs_inode_put(in);
    return rc;
}

/* The ORPHAN_FILE feature has a file with the numbers in place of the list. This
 * driver does not add to it. */
static int orphan_file_recover(struct ext4_volume *vol)
{
    u32 per_block = (vol->block_size - sizeof(struct ext4_orphan_tail)) / sizeof(u32);
    struct vfs_inode *file;
    int rc = ext4_iget(vol->sb, vol->super->orphan_file_inum, &file);

    if (rc < 0)
        return rc;
    for (u32 index = 0; rc == 0 && index < file->size >> vol->block_bits; index++) {
        struct ext4_orphan_tail *tail;
        struct ext4_map map;
        struct buffer *b;
        u32 *inos;

        rc = ext4_map(file, index, &map);
        if (rc < 0 || !map.block)
            break;
        rc = buffer_read(&vol->cache, map.block, &b);
        if (rc < 0)
            break;
        inos = (u32 *)b->data;
        for (u32 i = 0; rc == 0 && i < per_block; i++) {
            struct vfs_inode *in;

            if (!inos[i])
                continue;
            rc = ext4_iget(vol->sb, inos[i], &in);
            if (rc == 0)
                rc = orphan_finish(in);
        }
        if (rc == 0)
            rc = ext4_begin(vol);
        if (rc == 0) {
            memset(inos, 0, per_block * sizeof(*inos));
            tail = (struct ext4_orphan_tail *)(inos + per_block);
            if (vol->csum) {
                u32 csum = crc32c(ext4_i(file)->csum_seed, &b->block, sizeof(b->block));

                tail->checksum = crc32c(csum, inos, per_block * sizeof(*inos));
            }
            ext4_dirty(vol, b);
            rc = ext4_end(vol, 0);
        }
        buffer_release(&vol->cache, b);
    }
    if (rc == 0)
        rc = ext4_begin(vol);
    if (rc == 0) {
        vol->super->feature_ro_compat &= ~EXT4_RO_ORPHAN_PRESENT;
        ext4_dirty(vol, vol->super_buf);
        rc = ext4_end(vol, 0);
    }
    vfs_inode_put(file);
    return rc;
}

int ext4_orphans_recover(struct ext4_volume *vol)
{
    u32 ino = vol->super->last_orphan, count = 0;
    int rc = 0;

    /* All of the list first, as removing one changes the one before it. */
    while (ino && count <= vol->inodes) {
        struct ext4_disk_inode *raw;
        struct vfs_inode *in;
        struct buffer *b;

        rc = ext4_iget(vol->sb, ino, &in);
        if (rc < 0)
            return rc;
        if (!list_empty(&ext4_i(in)->orphan)) {
            vfs_inode_put(in);
            break;
        }
        rc = inode_read(vol, ino, &b, &raw);
        if (rc < 0) {
            vfs_inode_put(in);
            return rc;
        }
        ext4_i(in)->next_orphan = ino = raw->dtime;
        buffer_release(&vol->cache, b);
        list_add_tail(&ext4_i(in)->orphan, &vol->orphans);
        count++;
    }
    while (rc == 0 && !list_empty(&vol->orphans))
        rc = orphan_finish(list_entry(vol->orphans.next, struct ext4_inode, orphan)->vfs);
    if (count)
        klog(KLOG_WARN, "%s: released %u files that were deleted or truncated",
             vol->dev->name, count);
    if (rc == 0 && (vol->super->feature_ro_compat & EXT4_RO_ORPHAN_PRESENT))
        rc = orphan_file_recover(vol);
    return rc;
}

/* ----------------------------------------------------------------- the end -- */

/* The block with extended attributes can belong to several inodes. */
static int xattr_release(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    struct ext4_xattr_header *header;
    struct buffer *b;
    u64 block = ei->xattr_block;
    int rc;

    if (!block)
        return 0;
    rc = buffer_read(&vol->cache, block, &b);
    if (rc < 0)
        return rc;
    header = (struct ext4_xattr_header *)b->data;
    if (header->magic != EXT4_XATTR_MAGIC) {
        buffer_release(&vol->cache, b);
        return ext4_fail(vol, -EIO, "corrupt extended attributes of inode", in->ino);
    }
    if (header->refcount > 1) {
        header->refcount--;
        if (vol->csum) {
            u32 csum = crc32c(vol->csum_seed, &block, sizeof(block));

            header->checksum = 0;
            header->checksum = crc32c(csum, b->data, vol->block_size);
        }
        in->blocks -= vol->cache.sectors;
        ext4_dirty(vol, b);
        buffer_release(&vol->cache, b);
    } else {
        buffer_release(&vol->cache, b);
        rc = ext4_free_blocks(in, block, 1, BUFFER_META);
    }
    ei->xattr_block = 0;
    return rc < 0 ? rc : ext4_store(in);
}

static int inode_release(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct ext4_inode *ei = ext4_i(in);
    int rc = ext4_begin(vol);

    if (rc < 0)
        return rc;
    /* A new inode that never got a name is not on the list yet. */
    rc = ext4_orphan_add(in);
    if (rc == 0)
        rc = xattr_release(in);
    rc = ext4_end(vol, rc);
    if (rc == 0 && (ei->flags & EXT4_FL_EXTENTS))
        rc = ext4_free_from(in, 0);
    if (rc == 0)
        rc = ext4_begin(vol);
    if (rc < 0)
        return rc;
    rc = ext4_orphan_remove(in);
    in->size = 0;
    ei->next_orphan = (u32)(ktime_realtime_ns() / NSEC_PER_SEC);    /* dtime */
    if (rc == 0)
        rc = ext4_store(in);
    if (rc == 0)
        rc = ext4_free_ino(vol, in->ino, ext4_is_dir(in));
    return ext4_end(vol, rc);
}

/* The last reference is gone. With no name left either, so is the file. */
void ext4_iput(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);

    if (!in->nlink && !(in->i_sb->s_flags & VFS_RDONLY)) {
        int rc = inode_release(in);

        if (rc < 0)
            klog(KLOG_ERROR, "%s: could not release inode %u: %d", vol->dev->name,
                 in->ino, rc);
    }
    inode_destroy(in);
}
