/*
 * dir.c - directories, and the operations on names.
 *
 * A directory is a file of blocks that are fully tiled by records: every record
 * reaches to the next one, and the last to the end of the block. A record without an
 * inode is free space. With METADATA_CSUM, a block ends with a checksum that looks
 * like such a record. Large directories also have a tree, see htree.c.
 */
#include <klog.h>
#include <uapi/dirent.h>
#include <uapi/syscall.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* A directory with more subdirectories has a link count of 1, for "many". */
#define LINKS_MAX 65000u

/* ---------------------------------------------------------- one block ------ */

u32 ext4_dir_space(const struct ext4_volume *vol)
{
    return vol->block_size - (vol->csum ? sizeof(struct ext4_dirent_tail) : 0);
}

u32 ext4_dirent_size(size_t name_len)
{
    return (u32)ALIGN_UP(sizeof(struct ext4_dirent) + name_len, 4);
}

static struct ext4_dirent_tail *dir_tail(const struct ext4_volume *vol, u8 *data)
{
    return (struct ext4_dirent_tail *)(data + ext4_dir_space(vol));
}

static u32 dir_csum(const struct vfs_inode *dir, const u8 *data)
{
    return crc32c(ext4_i(dir)->csum_seed, data, ext4_dir_space(ext4_vol(dir)));
}

struct ext4_dirent *ext4_dirent_at(const struct ext4_volume *vol, u8 *data, u32 off)
{
    struct ext4_dirent *de = (struct ext4_dirent *)(data + off);
    u32 room = ext4_dir_space(vol) - off;

    /* In the root of a tree, ".." reaches over the place of the checksum. */
    if (room < sizeof(*de) || de->rec_len < sizeof(*de) ||
        (de->rec_len > room && off + de->rec_len != vol->block_size) ||
        de->rec_len % 4 || de->name_len > de->rec_len - sizeof(*de))
        return NULL;
    return de;
}

void ext4_dir_clear(const struct ext4_volume *vol, u8 *data)
{
    struct ext4_dirent *de = (struct ext4_dirent *)data;

    memset(data, 0, vol->block_size);
    de->rec_len = (u16)ext4_dir_space(vol);
    if (vol->csum) {
        struct ext4_dirent_tail *tail = dir_tail(vol, data);

        tail->rec_len = sizeof(*tail);
        tail->type = EXT4_FT_CSUM;
    }
}

int ext4_block_find(const struct ext4_volume *vol, u8 *data, const char *name,
                    size_t len, struct ext4_dirent **found, struct ext4_dirent **before)
{
    struct ext4_dirent *de, *prev = NULL;

    for (u32 off = 0; off < ext4_dir_space(vol); off += de->rec_len) {
        de = ext4_dirent_at(vol, data, off);
        if (!de)
            return -EIO;
        if (de->ino && de->name_len == len && !memcmp(de->name, name, len)) {
            *found = de;
            *before = prev;
            return 0;
        }
        prev = de;
    }
    return -ENOENT;
}

int ext4_block_add(const struct ext4_volume *vol, u8 *data, const char *name,
                   size_t len, u32 ino, u8 type)
{
    u32 need = ext4_dirent_size(len);
    struct ext4_dirent *de;

    for (u32 off = 0; off < ext4_dir_space(vol); off += de->rec_len) {
        u32 used;

        de = ext4_dirent_at(vol, data, off);
        if (!de)
            return -EIO;
        used = de->ino ? ext4_dirent_size(de->name_len) : 0;
        if (de->rec_len < used + need)
            continue;
        if (used) {
            struct ext4_dirent *behind = (struct ext4_dirent *)((u8 *)de + used);

            behind->rec_len = (u16)(de->rec_len - used);
            de->rec_len = (u16)used;
            de = behind;
        }
        de->ino = ino;
        de->name_len = (u8)len;
        de->type = type;
        memcpy(de->name, name, len);
        return 0;
    }
    return -ENOSPC;
}

int ext4_dirent_report(const struct ext4_dirent *de, s64 next,
                       struct kdirent *out, size_t cap)
{
    static const u8 types[] = {
        [EXT4_FT_REG] = DT_REG, [EXT4_FT_DIR] = DT_DIR, [EXT4_FT_CHR] = DT_CHR,
        [EXT4_FT_BLK] = DT_BLK, [EXT4_FT_FIFO] = DT_FIFO,
        [EXT4_FT_SOCK] = DT_SOCK, [EXT4_FT_LNK] = DT_LNK,
    };

    if (sizeof(*out) + (size_t)de->name_len + 1 > cap)
        return -EINVAL;
    out->d_ino = de->ino;
    out->d_off = next;
    out->d_reclen = (u16)(sizeof(*out) + de->name_len);
    out->d_type = de->type < ARRAY_SIZE(types) ? types[de->type] : DT_UNKNOWN;
    out->d_namlen = de->name_len;
    memcpy(out->d_name, de->name, de->name_len);
    out->d_name[de->name_len] = '\0';
    return 1;
}

/* ------------------------------------------------- blocks of a directory --- */

static u32 dir_blocks(const struct vfs_inode *dir)
{
    return (u32)(dir->size >> ext4_vol(dir)->block_bits);
}

/* Blocks of the hash tree look like one record, unused or "..", to the end of the
 * block. Their checksum is somewhere else, and htree.c takes care of it. */
static bool looks_like_tree(const struct ext4_volume *vol, const struct vfs_inode *dir,
                            const u8 *data, u32 index)
{
    const struct ext4_dirent *de = (const struct ext4_dirent *)data;

    if (!(ext4_i(dir)->flags & EXT4_FL_INDEX))
        return false;
    return index == 0 || (!de->ino && de->rec_len == vol->block_size);
}

int ext4_dir_read(struct vfs_inode *dir, u32 index, struct buffer **out)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_map map;
    int rc = ext4_map(dir, index, &map);

    if (rc < 0)
        return rc;
    if (!map.block || map.unwritten)
        return ext4_fail(vol, -EIO, "hole in directory", dir->ino);
    rc = buffer_read(&vol->cache, map.block, out);
    if (rc < 0)
        return rc;
    if (vol->csum && !((*out)->flags & BUFFER_CHECKED) &&
        !looks_like_tree(vol, dir, (*out)->data, index)) {
        if (dir_tail(vol, (*out)->data)->checksum != dir_csum(dir, (*out)->data)) {
            klog(KLOG_ERROR, "%s: wrong checksum in directory %u, block %u",
                 vol->dev->name, dir->ino, index);
            buffer_release(&vol->cache, *out);
            return -EIO;
        }
        (*out)->flags |= BUFFER_CHECKED;
    }
    return 0;
}

void ext4_dir_store(struct vfs_inode *dir, struct buffer *b)
{
    struct ext4_volume *vol = ext4_vol(dir);

    if (vol->csum)
        dir_tail(vol, b->data)->checksum = dir_csum(dir, b->data);
    ext4_dirty(vol, b);
}

int ext4_dir_append(struct vfs_inode *dir, u32 *index, struct buffer **out)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_map last = { 0 };
    u32 got;
    u64 block;
    int rc = 0;

    *index = dir_blocks(dir);
    if (*index)
        rc = ext4_map(dir, *index - 1, &last);
    if (rc == 0)
        rc = ext4_alloc_blocks(dir, last.block ? last.block + 1 : 0, 1, false, &block,
                               &got);
    if (rc < 0)
        return rc;
    rc = ext4_extent_add(dir, *index, block, 1, false);
    if (rc == 0)
        rc = buffer_new(&vol->cache, block, out);
    if (rc < 0) {
        ext4_free_blocks(dir, block, 1, true);
        return rc;
    }
    ext4_dir_clear(vol, (*out)->data);
    ext4_dir_store(dir, *out);
    dir->size += vol->block_size;
    return ext4_store(dir);
}

/* ------------------------------------------------------- names -------------- */

static u8 type_of(const struct vfs_inode *in)
{
    switch (in->mode & VFS_IFMT) {
    case VFS_IFDIR: return EXT4_FT_DIR;
    case VFS_IFLNK: return EXT4_FT_LNK;
    case VFS_IFREG: return EXT4_FT_REG;
    case VFS_IFCHR: return EXT4_FT_CHR;
    case VFS_IFBLK: return EXT4_FT_BLK;
    case VFS_IFIFO: return EXT4_FT_FIFO;
    case VFS_IFSOCK: return EXT4_FT_SOCK;
    default:        return EXT4_FT_UNKNOWN;
    }
}

/* Where a name is. The buffer is held. */
struct slot {
    struct buffer *b;
    struct ext4_dirent *de;
    struct ext4_dirent *prev;   /* the record before it in the block, or NULL */
};

static int dir_find(struct vfs_inode *dir, const char *name, struct slot *slot)
{
    struct ext4_volume *vol = ext4_vol(dir);
    size_t len = strlen(name);

    /* ".." is in the first block, in a place of its own if there is a tree. */
    if (ext4_has_tree(dir) && strcmp(name, ".."))
        return ext4_tree_find(dir, name, len, &slot->b, &slot->de, &slot->prev);

    for (u32 index = 0; index < dir_blocks(dir); index++) {
        int rc = ext4_dir_read(dir, index, &slot->b);

        if (rc < 0)
            return rc;
        rc = ext4_block_find(vol, slot->b->data, name, len, &slot->de, &slot->prev);
        if (rc == 0)
            return 0;
        buffer_release(&vol->cache, slot->b);
        if (rc != -ENOENT)
            return rc;
    }
    return -ENOENT;
}

static int dir_add(struct vfs_inode *dir, const char *name, u32 ino, u8 type)
{
    struct ext4_volume *vol = ext4_vol(dir);
    size_t len = strlen(name);
    struct buffer *b;
    u32 index;
    int rc;

    vfs_touch(dir);
    ext4_i(dir)->version++;
    if (ext4_has_tree(dir)) {
        rc = ext4_tree_add(dir, name, len, ino, type);
        return rc < 0 ? rc : ext4_store(dir);
    }

    for (index = 0; index < dir_blocks(dir); index++) {
        rc = ext4_dir_read(dir, index, &b);
        if (rc < 0)
            return rc;
        rc = ext4_block_add(vol, b->data, name, len, ino, type);
        if (rc == 0)
            ext4_dir_store(dir, b);
        buffer_release(&vol->cache, b);
        if (rc != -ENOSPC)
            return rc < 0 ? rc : ext4_store(dir);
    }

    if (dir_blocks(dir) == 1 && vol->dir_index) {
        rc = ext4_tree_create(dir);
        if (rc == 0)
            rc = ext4_tree_add(dir, name, len, ino, type);
        return rc < 0 ? rc : ext4_store(dir);
    }

    rc = ext4_dir_append(dir, &index, &b);
    if (rc < 0)
        return rc;
    rc = ext4_block_add(vol, b->data, name, len, ino, type);
    ext4_dir_store(dir, b);
    buffer_release(&vol->cache, b);
    return rc;
}

/* Store a block with a record that was changed. Releases the buffer. */
static int dir_changed(struct vfs_inode *dir, struct slot *slot)
{
    struct ext4_volume *vol = ext4_vol(dir);

    /* ".." of a directory with a tree is in the root of that, which has another kind
     * of checksum. */
    if (ext4_has_tree(dir) && slot->de->name_len == 2 && !memcmp(slot->de->name, "..", 2))
        ext4_tree_store(dir, slot->b);
    else
        ext4_dir_store(dir, slot->b);
    buffer_release(&vol->cache, slot->b);
    ext4_i(dir)->version++;
    vfs_touch(dir);
    return ext4_store(dir);
}

/* Remove a record by making the one before it longer. */
static int dir_remove(struct vfs_inode *dir, const char *name)
{
    struct slot slot;
    int rc = dir_find(dir, name, &slot);

    if (rc < 0)
        return rc;
    if (slot.prev)
        slot.prev->rec_len = (u16)(slot.prev->rec_len + slot.de->rec_len);
    else
        slot.de->ino = 0;
    return dir_changed(dir, &slot);
}

/* Point an existing record at another inode. */
static int dir_replace(struct vfs_inode *dir, const char *name, u32 ino, u8 type)
{
    struct slot slot;
    int rc = dir_find(dir, name, &slot);

    if (rc < 0)
        return rc;
    slot.de->ino = ino;
    slot.de->type = type;
    return dir_changed(dir, &slot);
}

static bool is_dots(const struct ext4_dirent *de)
{
    return de->name[0] == '.' &&
           (de->name_len == 1 || (de->name_len == 2 && de->name[1] == '.'));
}

/* 1 if the directory holds only "." and "..", 0 if not, or -errno. The nodes of a tree
 * look like blocks without names, so they need no special care. */
static int dir_empty(struct vfs_inode *dir)
{
    struct ext4_volume *vol = ext4_vol(dir);

    for (u32 index = 0; index < dir_blocks(dir); index++) {
        struct ext4_dirent *de;
        struct buffer *b;
        int rc = ext4_dir_read(dir, index, &b);

        if (rc < 0)
            return rc;
        rc = 1;
        if (!looks_like_tree(vol, dir, b->data, index)) {
            for (u32 off = 0; rc == 1 && off < ext4_dir_space(vol); off += de->rec_len) {
                de = ext4_dirent_at(vol, b->data, off);
                if (!de) {
                    rc = -EIO;
                    break;
                }
                if (de->ino && !is_dots(de))
                    rc = 0;
            }
        }
        buffer_release(&vol->cache, b);
        if (rc <= 0)
            return rc;
    }
    return 1;
}

/* A subdirectory's ".." is a link to its parent. */
static int subdir_added(struct vfs_inode *dir)
{
    /* With 1 they are not counted any more. */
    if (dir->nlink > 1 && ++dir->nlink >= LINKS_MAX)
        dir->nlink = 1;
    return ext4_store(dir);
}

static int subdir_removed(struct vfs_inode *dir)
{
    if (dir->nlink > 2)
        dir->nlink--;
    return ext4_store(dir);
}

static bool can_add_subdir(const struct vfs_inode *dir)
{
    return dir->nlink < LINKS_MAX - 1 ||
           (ext4_vol(dir)->super->feature_ro_compat & EXT4_RO_DIR_NLINK);
}

/* Take one name away from `in`, whose record is already gone. */
static int drop_name(struct vfs_inode *dir, struct vfs_inode *in)
{
    int rc = 0;

    if (ext4_is_dir(in)) {
        in->nlink = 0;
        rc = subdir_removed(dir);
    } else if (in->nlink) {
        in->nlink--;
    }
    vfs_touch_ctime(in);
    if (rc == 0 && !in->nlink)
        return ext4_orphan_add(in);
    return rc < 0 ? rc : ext4_store(in);
}

/* ------------------------------------------------------------ operations --- */

static int ext4_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct slot slot;
    u32 ino;
    int rc = dir_find(dir, name, &slot);

    if (rc < 0)
        return rc;
    ino = slot.de->ino;
    buffer_release(&ext4_vol(dir)->cache, slot.b);
    rc = ext4_iget(dir->i_sb, ino, out);
    if (rc == 0 && !(*out)->nlink) {
        klog(KLOG_ERROR, "%s: '%s' in directory %u is inode %u, which is not in use",
             ext4_vol(dir)->dev->name, name, dir->ino, ino);
        (*out)->nlink = 1;              /* so that nothing is released */
        vfs_inode_put(*out);
        rc = -EIO;
    }
    return rc;
}

/* Give a new inode its first name. */
static int link_new(struct vfs_inode *dir, const char *name, struct vfs_inode *in,
                    u32 nlink)
{
    int rc = dir_add(dir, name, in->ino, type_of(in));

    if (rc == 0)
        in->nlink = nlink;
    return rc < 0 ? rc : ext4_store(in);
}

/* End an operation that made a new inode. An error releases it, which has to come
 * after the operation because it takes some of its own. */
static int end_new(struct vfs_inode *dir, int rc, struct vfs_inode *in,
                   struct vfs_inode **out)
{
    rc = ext4_end(ext4_vol(dir), rc);
    if (rc == 0 && out)
        *out = in;
    else
        vfs_inode_put(in);
    return rc;
}

static int ext4_create(struct vfs_inode *dir, const char *name, u32 mode,
                       struct vfs_inode **out)
{
    struct vfs_inode *in = NULL;
    int rc = ext4_begin(ext4_vol(dir));

    if (rc < 0)
        return rc;
    rc = ext4_new_inode(dir, VFS_IFREG | (mode & 07777), &in);
    if (rc == 0)
        rc = link_new(dir, name, in, 1);
    return end_new(dir, rc, in, out);
}

static int ext4_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct vfs_inode *in = NULL;
    int rc;

    if (!can_add_subdir(dir))
        return -EMLINK;
    rc = ext4_begin(vol);
    if (rc < 0)
        return rc;
    rc = ext4_new_inode(dir, VFS_IFDIR | (mode & 07777), &in);
    if (rc == 0) {
        struct buffer *b;
        u32 index;

        rc = ext4_dir_append(in, &index, &b);
        if (rc == 0) {
            ext4_block_add(vol, b->data, ".", 1, in->ino, EXT4_FT_DIR);
            ext4_block_add(vol, b->data, "..", 2, dir->ino, EXT4_FT_DIR);
            ext4_dir_store(in, b);
            buffer_release(&vol->cache, b);
        }
    }
    if (rc == 0)
        rc = link_new(dir, name, in, 2);
    if (rc == 0)
        rc = subdir_added(dir);
    return end_new(dir, rc, in, NULL);
}

static int ext4_mknod(struct vfs_inode *dir, const char *name, u32 mode, u32 rdev)
{
    struct vfs_inode *in = NULL;
    int rc = ext4_begin(ext4_vol(dir));

    if (rc < 0)
        return rc;
    rc = ext4_new_inode(dir, mode, &in);
    if (rc == 0) {
        ext4_set_rdev(in, rdev);
        rc = link_new(dir, name, in, 1);
    }
    return end_new(dir, rc, in, NULL);
}

static int ext4_symlink(struct vfs_inode *dir, const char *name, const char *target)
{
    size_t len = strlen(target);
    struct vfs_inode *in = NULL;
    int rc;

    if (len >= ext4_vol(dir)->block_size)
        return -ENAMETOOLONG;
    rc = ext4_begin(ext4_vol(dir));
    if (rc < 0)
        return rc;
    rc = ext4_new_inode(dir, VFS_IFLNK | 0777, &in);
    if (rc == 0 && len < sizeof(ext4_i(in)->link)) {
        ext4_i(in)->flags &= ~EXT4_FL_EXTENTS;
        memset(ext4_i(in)->link, 0, sizeof(ext4_i(in)->link));
        memcpy(ext4_i(in)->link, target, len);
        in->size = len;
    } else if (rc == 0) {
        ssize_t n = ext4_write_data(in, 0, target, len);

        rc = n < 0 ? (int)n : 0;
    }
    if (rc == 0)
        rc = link_new(dir, name, in, 1);
    return end_new(dir, rc, in, NULL);
}

static int ext4_link(struct vfs_inode *dir, const char *name, struct vfs_inode *target)
{
    int rc;

    if (target->nlink >= LINKS_MAX)
        return -EMLINK;
    rc = ext4_begin(ext4_vol(dir));
    if (rc < 0)
        return rc;
    rc = dir_add(dir, name, target->ino, type_of(target));
    if (rc == 0) {
        target->nlink++;
        vfs_touch_ctime(target);
        /* It can be open without a name, and then it was going to be released. */
        rc = ext4_orphan_remove(target);
    }
    if (rc == 0)
        rc = ext4_store(target);
    return ext4_end(ext4_vol(dir), rc);
}

static int ext4_unlink(struct vfs_inode *dir, const char *name)
{
    struct vfs_inode *in;
    int rc = ext4_lookup(dir, name, &in);

    if (rc < 0)
        return rc;
    rc = ext4_begin(ext4_vol(dir));
    if (rc == 0) {
        rc = dir_remove(dir, name);
        if (rc == 0)
            rc = drop_name(dir, in);
        rc = ext4_end(ext4_vol(dir), rc);
    }
    vfs_inode_put(in);
    return rc;
}

static int ext4_rmdir(struct vfs_inode *dir, const char *name)
{
    struct vfs_inode *in;
    int rc = ext4_lookup(dir, name, &in);

    if (rc < 0)
        return rc;
    rc = dir_empty(in);
    vfs_inode_put(in);
    if (rc < 0)
        return rc;
    return rc ? ext4_unlink(dir, name) : -ENOTEMPTY;
}

static int rename_in_operation(struct vfs_inode *odir, const char *oname,
                               struct vfs_inode *ndir, const char *nname,
                               struct vfs_inode *in, struct vfs_inode *victim)
{
    bool moves = ext4_is_dir(in) && odir != ndir;
    int rc;

    /* The new name first. It is what can fail, when the volume is full. */
    if (victim) {
        rc = dir_replace(ndir, nname, in->ino, type_of(in));
        if (rc == 0)
            rc = drop_name(ndir, victim);
    } else {
        rc = dir_add(ndir, nname, in->ino, type_of(in));
    }
    if (rc == 0)
        rc = dir_remove(odir, oname);
    if (rc == 0 && moves)
        rc = subdir_added(ndir);
    if (rc == 0 && moves)
        rc = dir_replace(in, "..", ndir->ino, EXT4_FT_DIR);
    if (rc == 0 && moves)
        rc = subdir_removed(odir);
    vfs_touch_ctime(in);
    return rc < 0 ? rc : ext4_store(in);
}

static int ext4_rename(struct vfs_inode *odir, const char *oname,
                       struct vfs_inode *ndir, const char *nname)
{
    struct vfs_inode *in, *victim = NULL;
    int rc = ext4_lookup(odir, oname, &in);

    if (rc < 0)
        return rc;
    rc = ext4_lookup(ndir, nname, &victim);
    if (rc == 0 && ext4_is_dir(victim)) {
        rc = dir_empty(victim);
        rc = rc < 0 ? rc : rc ? 0 : -ENOTEMPTY;
    } else if (rc == -ENOENT) {
        victim = NULL;
        rc = 0;
        if (ext4_is_dir(in) && odir != ndir && !can_add_subdir(ndir))
            rc = -EMLINK;
    }
    if (rc == 0)
        rc = ext4_begin(ext4_vol(odir));
    if (rc == 0) {
        rc = rename_in_operation(odir, oname, ndir, nname, in, victim);
        rc = ext4_end(ext4_vol(odir), rc);
    }
    vfs_inode_put(victim);
    vfs_inode_put(in);
    return rc;
}

static ssize_t ext4_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    if (ext4_i(in)->flags & EXT4_FL_EXTENTS)
        return pagecache_read(in, 0, buf, cap);
    if (in->size >= sizeof(ext4_i(in)->link))
        return -EIO;
    cap = (size_t)MIN((u64)cap, in->size);
    memcpy(buf, ext4_i(in)->link, cap);
    return (ssize_t)cap;
}

/* The position is a byte offset. Records can be joined between two calls, so this
 * walks from the start of the block and does not trust it to be a record. */
static int ext4_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                        size_t cap)
{
    struct ext4_volume *vol = ext4_vol(dir);
    u32 index = (u32)(*pos >> vol->block_bits);
    u32 from = (u32)(*pos & (vol->block_size - 1));

    if (ext4_lists_by_hash(dir))
        return ext4_tree_readdir(dir, pos, out, cap);

    for (; index < dir_blocks(dir); index++, from = 0) {
        struct ext4_dirent *de;
        struct buffer *b;
        int rc = ext4_dir_read(dir, index, &b);

        if (rc < 0)
            return rc;
        if (looks_like_tree(vol, dir, b->data, index) && index) {
            buffer_release(&vol->cache, b);
            continue;
        }
        for (u32 off = 0; rc == 0 && off < ext4_dir_space(vol); off += de->rec_len) {
            de = ext4_dirent_at(vol, b->data, off);
            if (!de) {
                rc = -EIO;
                break;
            }
            if (off < from || !de->ino)
                continue;
            /* The last record is followed by the next block. */
            u64 next = ((u64)index << vol->block_bits) + off + de->rec_len;

            if (off + de->rec_len >= ext4_dir_space(vol))
                next = (u64)(index + 1) << vol->block_bits;
            rc = ext4_dirent_report(de, (s64)next, out, cap);
            if (rc == 1)
                *pos = next;
        }
        buffer_release(&vol->cache, b);
        if (rc)
            return rc;
    }
    return 0;
}

const struct inode_ops ext4_inode_ops = {
    .lookup    = ext4_lookup,
    .create    = ext4_create,
    .mkdir     = ext4_mkdir,
    .mknod     = ext4_mknod,
    .rmdir     = ext4_rmdir,
    .unlink    = ext4_unlink,
    .rename    = ext4_rename,
    .symlink   = ext4_symlink,
    .link      = ext4_link,
    .readlink  = ext4_readlink,
    .read      = ext4_read,
    .read_pages = ext4_read_pages,
    .write_pages = ext4_write_pages,
    .make_writable = ext4_make_writable,
    .write     = ext4_write,
    .truncate  = ext4_truncate,
    .fallocate = ext4_fallocate,
    .store     = ext4_store_inode,
    .readdir   = ext4_readdir,
    .fsync     = ext4_fsync,
    .iput      = ext4_iput,
};
