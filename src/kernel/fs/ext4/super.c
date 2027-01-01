/*
 * super.c - mounting an ext4 volume.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

#define BLOCK_BITS_MAX 2u       /* 4 KiB, which is 1024 << 2 */

static u32 super_csum(const struct ext4_super *s)
{
    return crc32c(~0u, s, offsetof(struct ext4_super, checksum));
}

void ext4_seal_super(struct ext4_volume *vol)
{
    struct ext4_super *s = vol->super;

    s->free_blocks_count_lo = (u32)vol->free_blocks;
    if (s->feature_incompat & EXT4_INCOMPAT_64BIT)
        s->free_blocks_count_hi = (u32)(vol->free_blocks >> 32);
    s->free_inodes_count = vol->free_inodes;
    s->wtime = (u32)(ktime_realtime_ns() / NSEC_PER_SEC);
    if (vol->csum)
        s->checksum = super_csum(s);
    ext4_dirty(vol, vol->super_buf);
}

/* Write the superblock to its place at once. Only between transactions. */
static int super_write(struct ext4_volume *vol)
{
    int rc;

    if (vol->csum)
        vol->super->checksum = super_csum(vol->super);
    rc = block_write(vol->dev, vol->super_buf->block * vol->cache.sectors,
                     vol->cache.sectors, vol->super_buf->data);
    return rc < 0 ? rc : block_flush(vol->dev);
}

/* ------------------------------------------------------------------- opening -- */

static bool super_sane(const struct ext4_super *s, const struct block_device *dev)
{
    u32 block_size = EXT4_SUPER_OFFSET << s->log_block_size;
    u64 blocks = ext4_join(s->blocks_count_lo, s->feature_incompat & EXT4_INCOMPAT_64BIT
                                                   ? s->blocks_count_hi : 0);

    return s->rev_level && s->inode_size >= EXT4_OLD_INODE_SIZE &&
           s->inode_size <= block_size && !(s->inode_size & (s->inode_size - 1)) &&
           s->blocks_per_group && s->blocks_per_group <= block_size * 8 &&
           s->blocks_per_group % 8 == 0 &&
           s->inodes_per_group && s->inodes_per_group <= block_size * 8 &&
           s->inodes_per_group % 8 == 0 &&
           s->first_data_block == (block_size == EXT4_SUPER_OFFSET) &&
           blocks > s->first_data_block &&
           blocks <= dev->sectors / (block_size / BLOCK_SECTOR_SIZE);
}

/* Returns whether the volume can be mounted, and with *writable, also written. */
static bool super_supported(const struct ext4_super *s, const char *name, bool *writable)
{
    u32 unknown = s->feature_incompat & ~EXT4_INCOMPAT_KNOWN;

    if (s->log_block_size > BLOCK_BITS_MAX || unknown ||
        s->log_cluster_size != s->log_block_size ||
        !(s->feature_incompat & EXT4_INCOMPAT_EXTENTS) ||
        !(s->feature_incompat & EXT4_INCOMPAT_FILETYPE)) {
        klog(KLOG_WARN, "%s: ext4 volume with unsupported features (0x%x)", name,
             unknown);
        return false;
    }
    unknown = s->feature_ro_compat & ~EXT4_RO_KNOWN;
    if (unknown) {
        klog(KLOG_WARN, "%s: features (0x%x) only allow to read this volume", name,
             unknown);
        *writable = false;
    }
    if (s->state & EXT4_STATE_ERROR) {
        klog(KLOG_WARN, "%s: has errors, run e2fsck; mounted read-only", name);
        *writable = false;
    }
    return true;
}

/* Read the superblock of `dev`. Returns -EINVAL if it is not a volume that this driver
 * can use. */
static int super_read(struct block_device *dev, struct ext4_super *s, bool *writable)
{
    int rc = block_read(dev, EXT4_SUPER_OFFSET / BLOCK_SECTOR_SIZE,
                        sizeof(*s) / BLOCK_SECTOR_SIZE, s);

    if (rc < 0)
        return rc;
    *writable = dev->write != NULL;
    if (s->magic != EXT4_MAGIC || !super_supported(s, dev->name, writable))
        return -EINVAL;
    if (super_sane(s, dev) && (!(s->feature_ro_compat & EXT4_RO_METADATA_CSUM) ||
                               s->checksum == super_csum(s)))
        return 0;
    klog(KLOG_ERROR, "%s: corrupt ext4 superblock", dev->name);
    return -EINVAL;
}

static void volume_close(struct ext4_volume *vol)
{
    ext4_journal_close(vol);
    ext4_groups_close(vol);
    ext4_listing_free(vol);
    buffer_release(&vol->cache, vol->super_buf);
    buffer_cache_destroy(&vol->cache);
}

/* Returns 1 if the journal was replayed. Then everything has to be read again. */
static int volume_open(struct ext4_volume *vol, struct vfs_super *sb,
                       struct block_device *dev, const struct ext4_super *s)
{
    u32 inodes_per_block;
    int rc;

    *vol = (struct ext4_volume){
        .sb = sb,
        .dev = dev,
        .block_size = EXT4_SUPER_OFFSET << s->log_block_size,
        .block_bits = 10 + s->log_block_size,
        .blocks = ext4_join(s->blocks_count_lo,
                            s->feature_incompat & EXT4_INCOMPAT_64BIT
                                ? s->blocks_count_hi : 0),
        .first_block = s->first_data_block,
        .blocks_per_group = s->blocks_per_group,
        .inodes_per_group = s->inodes_per_group,
        .inodes = s->inodes_count,
        .first_ino = s->first_ino,
        .inode_size = s->inode_size,
        .desc_size = s->feature_incompat & EXT4_INCOMPAT_64BIT ? s->desc_size
                                                               : EXT4_DESC_SIZE_32,
        .csum = s->feature_ro_compat & EXT4_RO_METADATA_CSUM,
        .dir_index = s->feature_compat & EXT4_COMPAT_DIR_INDEX,
    };
    list_init(&vol->orphans);
    for (u32 i = 0; i < EXT4_INODE_BUCKETS; i++)
        list_init(&vol->inode_hash[i]);

    if (vol->desc_size < EXT4_DESC_SIZE_32 || vol->desc_size > vol->block_size ||
        vol->block_size % vol->desc_size)
        return -EIO;
    if (vol->csum)
        vol->csum_seed = s->feature_incompat & EXT4_INCOMPAT_CSUM_SEED
                             ? s->checksum_seed : crc32c(~0u, s->uuid, sizeof(s->uuid));
    vol->hash_version = MIN(s->def_hash_version, EXT4_HASH_TEA);
    if (s->flags & EXT4_FLAG_UNSIGNED_HASH)
        vol->hash_version += EXT4_HASH_UNSIGNED;
    vol->extra_isize = (u16)MIN((u32)MAX(s->want_extra_isize, s->min_extra_isize),
                                vol->inode_size - EXT4_OLD_INODE_SIZE);
    if (!vol->extra_isize && vol->inode_size > EXT4_OLD_INODE_SIZE)
        vol->extra_isize = sizeof(struct ext4_disk_inode) - EXT4_OLD_INODE_SIZE;
    inodes_per_block = vol->block_size / vol->inode_size;
    vol->table_blocks = (vol->inodes_per_group + inodes_per_block - 1) / inodes_per_block;
    vol->group_count = (u32)((vol->blocks - vol->first_block + vol->blocks_per_group - 1) /
                             vol->blocks_per_group);
    if ((u64)vol->group_count * vol->inodes_per_group != vol->inodes)
        return -EIO;

    rc = buffer_cache_init(&vol->cache, dev, vol->block_size, vol->blocks);
    if (rc == 0)
        rc = buffer_read(&vol->cache, EXT4_SUPER_OFFSET / vol->block_size,
                         &vol->super_buf);
    if (rc < 0)
        return rc;
    vol->super = (struct ext4_super *)(vol->super_buf->data +
                                       EXT4_SUPER_OFFSET % vol->block_size);
    rc = ext4_groups_open(vol);
    return rc < 0 ? rc : ext4_journal_open(vol);
}

/* Note that the volume is in use, so that after a crash its journal is replayed. */
static int mark_in_use(struct ext4_volume *vol)
{
    struct ext4_super *s = vol->super;

    s->mtime = (u32)(ktime_realtime_ns() / NSEC_PER_SEC);
    s->mnt_count++;
    if (s->feature_compat & EXT4_COMPAT_HAS_JOURNAL)
        s->feature_incompat |= EXT4_INCOMPAT_RECOVER;
    else
        s->state &= (u16)~EXT4_STATE_VALID;
    return super_write(vol);
}

/* ------------------------------------------------------------ the VFS side --- */

static int ext4_writeback(struct vfs_super *sb)
{
    return ext4_commit(sb->s_private);
}

static int ext4_stop(struct vfs_super *sb)
{
    struct ext4_volume *vol = sb->s_private;
    int rc = ext4_commit(vol);

    if (rc == 0)
        rc = ext4_checkpoint(vol, true);
    if (rc == 0) {
        vol->super->feature_incompat &= ~EXT4_INCOMPAT_RECOVER;
        vol->super->state |= EXT4_STATE_VALID;
        rc = super_write(vol);
    }
    sb->s_flags |= VFS_RDONLY;
    return rc;
}

/* Begin to write to the volume. */
static int start_writing(struct ext4_volume *vol)
{
    int rc = mark_in_use(vol);

    if (rc == 0) {
        vol->sb->s_flags &= ~VFS_RDONLY;
        rc = ext4_orphans_recover(vol);
        if (rc < 0)
            ext4_fail(vol, rc, "could not release deleted files, first",
                      vol->super->last_orphan);
    }
    return rc;
}

static int ext4_remount(struct vfs_super *sb, bool read_only)
{
    struct ext4_volume *vol = sb->s_private;

    if (read_only)
        return ext4_stop(sb);
    return vol->writable && !vol->failed ? start_writing(vol) : -EROFS;
}

static int ext4_statfs(struct vfs_super *sb, struct statfs *out)
{
    const struct ext4_volume *vol = sb->s_private;

    /* Without the two bitmaps and the inodes of each group. */
    out->f_blocks = vol->blocks - vol->first_block -
                    (u64)vol->group_count * (vol->table_blocks + 2);
    out->f_bfree = vol->free_blocks;
    out->f_bavail = vol->free_blocks - MIN(vol->free_blocks, vol->reserved_blocks);
    out->f_files = vol->inodes;
    out->f_ffree = vol->free_inodes;
    return 0;
}

static void ext4_release(struct vfs_super *sb)
{
    volume_close(sb->s_private);
    kfree(sb->s_private, sizeof(struct ext4_volume));
    kfree(sb, sizeof(*sb));
}

static const struct super_ops ext4_super_ops = {
    .writeback = ext4_writeback,
    .stop      = ext4_stop,
    .remount   = ext4_remount,
    .statfs    = ext4_statfs,
    .release   = ext4_release,
};

static int ext4_mount(const struct vfs_source *source, struct vfs_super **out)
{
    struct ext4_volume *vol = kmalloc_zeroed(sizeof(*vol));
    struct ext4_super *s = kmalloc(sizeof(*s));
    struct vfs_super *sb = kmalloc_zeroed(sizeof(*sb));
    struct block_device *dev = source->dev;
    struct vfs_inode *root = NULL;
    bool writable = false;
    int rc = -ENOMEM;

    if (!vol || !s || !sb)
        goto fail;
    sb->s_magic = EXT4_MAGIC;
    sb->s_name = "ext4";
    sb->s_private = vol;
    sb->s_ops = &ext4_super_ops;
    sb->s_flags = VFS_RDONLY;
    list_init(&sb->s_inodes);

    for (int attempt = 0;; attempt++) {
        rc = super_read(dev, s, &writable);
        if (rc < 0)
            goto fail;
        rc = volume_open(vol, sb, dev, s);
        if (rc == 0)
            break;
        volume_close(vol);
        if (rc < 0 || attempt) {
            klog(KLOG_ERROR, "%s: could not open the ext4 volume: %d", dev->name, rc);
            rc = rc < 0 ? rc : -EIO;
            goto fail;
        }
    }
    sb->s_blocksize = vol->block_size;
    vol->writable = writable;

    rc = ext4_iget(sb, EXT4_ROOT_INO, &root);
    if (rc == 0 && (!ext4_is_dir(root) || !root->nlink)) {
        root->nlink = 1;                /* so that it is not released */
        rc = -EIO;
    }
    if (rc == 0) {
        sb->s_root_inode = root;
        if (writable && !source->read_only)
            rc = start_writing(vol);
        if (vol->failed)
            rc = 0;                     /* it can still be read */
    }
    if (rc < 0) {
        klog(KLOG_ERROR, "%s: could not mount: %d", dev->name, rc);
        vfs_inode_put(root);
        volume_close(vol);
        goto fail;
    }
    klog(KLOG_INFO, "%s: ext4, %llu blocks of %u bytes, %llu free, %u inodes%s%s",
         dev->name, (unsigned long long)vol->blocks, vol->block_size,
         (unsigned long long)vol->free_blocks, vol->inodes,
         vol->super->feature_compat & EXT4_COMPAT_HAS_JOURNAL ? "" : ", no journal",
         sb->s_flags & VFS_RDONLY ? ", read-only" : "");
    kfree(s, sizeof(*s));
    *out = sb;
    return 0;

fail:
    kfree(sb, sizeof(*sb));
    kfree(s, sizeof(*s));
    kfree(vol, sizeof(*vol));
    return rc;
}

static struct fs_type ext4_type = {
    .name = "ext4",
    .flags = VFS_ON_DEVICE,
    .mount = ext4_mount,
};

void vfs_init_ext4(void)
{
    vfs_register_type(&ext4_type);
}
