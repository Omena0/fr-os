/*
 * inode.c - inodes: their life, times, attributes and storage.
 */
#include <export.h>
#include <hashtable.h>
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <panic.h>
#include <uapi/errno.h>
#include "internal.h"

/* Inodes by the filesystem and the number that it knows them by. An inode is in memory
 * as long as a name in the cache or an open file has it, see dentry.c. */
#define INODE_BUCKETS 4096u

static struct hash_table inodes;

void vfs_i_init(void)
{
    if (hash_init(&inodes, INODE_BUCKETS) < 0)
        panic("vfs: no memory for the table of inodes");
}

static u64 inode_hash(const struct vfs_super *sb, u64 key)
{
    return (u64)(uintptr_t)sb ^ key;
}

static u32 vfs_next_ino(void)
{
    static u32 global_ino;
    return (u32)__atomic_add_fetch(&global_ino, 1, __ATOMIC_RELAXED);
}

void vfs_super_init(struct vfs_super *sb)
{
    list_init(&sb->s_inodes);
    list_init(&sb->s_dirty);
}
EXPORT_SYMBOL(vfs_super_init);

struct vfs_inode *vfs_inode_create(struct vfs_super *sb)
{
    struct vfs_inode *in = kmalloc_zeroed(sizeof(*in));

    if (!in)
        return NULL;
    in->i_sb = sb;
    in->ino = vfs_next_ino();
    in->atime = in->mtime = in->ctime = ktime_realtime_ns();
    refcount_set(&in->i_refs, 1);
    list_init(&in->i_sb_list);
    list_init(&in->i_hash);
    pagecache_init(in);
    if (sb) {
        vfs_lock();
        list_add_tail(&in->i_sb_list, &sb->s_inodes);
        vfs_unlock();
    }
    return in;
}
EXPORT_SYMBOL(vfs_inode_create);

struct vfs_inode *vfs_inode_get(struct vfs_inode *in)
{
    if (in)
        refcount_inc(&in->i_refs);
    return in;
}

void vfs_inode_hash(struct vfs_inode *in, u64 key)
{
    in->i_key = key;
    list_add(&in->i_hash, hash_bucket(&inodes, inode_hash(in->i_sb, key)));
}
EXPORT_SYMBOL(vfs_inode_hash);

void vfs_inode_unhash(struct vfs_inode *in)
{
    list_del_init(&in->i_hash);
}

struct vfs_inode *vfs_inode_find(struct vfs_super *sb, u64 key)
{
    struct vfs_inode *in;

    list_for_each_entry(in, hash_bucket(&inodes, inode_hash(sb, key)), i_hash)
        if (in->i_sb == sb && in->i_key == key)
            return vfs_inode_get(in);
    return NULL;
}
EXPORT_SYMBOL(vfs_inode_find);

/* What was written to a file that still has a name has to get to the disk. */
static void drop_pages(struct vfs_inode *in)
{
    int rc = in->nlink ? pagecache_write(in) : 0;

    if (rc < 0)
        klog_emit(KLOG_ERROR, "vfs", "%s: lost data of inode %u: %d", in->i_sb->s_name,
                  in->ino, rc);
    pagecache_drop(in);
}

/* The final decrement happens under the lock, so that nobody
 * finds an inode that is on its way out. */
void vfs_inode_put(struct vfs_inode *in)
{
    if (!in)
        return;
    vfs_lock();
    if (refcount_dec_and_test(&in->i_refs)) {
        list_del_init(&in->i_sb_list);
        vfs_inode_unhash(in);
        drop_pages(in);
        if (in->i_ops && in->i_ops->iput)
            in->i_ops->iput(in);     /* driver state, and storage if unlinked */
        kfree(in, sizeof(*in));
    }
    vfs_unlock();
}
EXPORT_SYMBOL(vfs_inode_put);

/* ------------------------------------------------------------- times ------- */

void vfs_touch_ctime(struct vfs_inode *in)
{
    in->ctime = ktime_realtime_ns();
}
EXPORT_SYMBOL(vfs_touch_ctime);

void vfs_touch(struct vfs_inode *in)
{
    in->mtime = in->ctime = ktime_realtime_ns();
}
EXPORT_SYMBOL(vfs_touch);

/* How old the access time gets before a read updates it. */
#define ATIME_MAX_AGE_NS (24ULL * 3600 * NSEC_PER_SEC)

/*
 * Note that the contents have been read. Storing that every time would turn each
 * read into a write, so it is done if the last access was before the last change,
 * which is what programs look at, or a day ago. Under vfs_lock().
 */
void vfs_accessed(const struct vfs_path *path)
{
    struct vfs_inode *in = path->dentry->d_inode;
    u32 flags = path->mnt->mnt_flags;
    u64 now = ktime_realtime_ns();

    if (vfs_may_write(path) < 0 || (flags & MS_NOATIME) ||
        ((flags & MS_NODIRATIME) && vfs_is_dir(in)))
        return;
    if (in->i_sb->s_flags & VFS_SHARED)
        return;                 /* the other side does it */
    if (in->atime > in->mtime && in->atime > in->ctime &&
        now - in->atime < ATIME_MAX_AGE_NS && !(flags & MS_STRICTATIME))
        return;
    in->atime = now;
    /* The read itself has worked, and a lost access time is not worth failing it. */
    if (in->i_ops->store)
        in->i_ops->store(in, VFS_ATTR_ATIME);
}

/* For what depends on attributes that somebody else may have changed. */
void vfs_refresh(struct vfs_inode *in)
{
    if (in->i_ops->refresh)
        in->i_ops->refresh(in);
}

u64 vfs_inode_size(struct vfs_inode *in)
{
    u64 size;

    vfs_lock();
    vfs_refresh(in);
    size = in->size;
    vfs_unlock();
    return size;
}

void vfs_stat_inode(struct vfs_inode *in, struct kstat *st)
{
    memset(st, 0, sizeof(*st));
    vfs_lock();
    vfs_refresh(in);
    st->size = in->size;
    st->blksize = in->i_sb->s_blocksize;
    st->blocks = in->blocks;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    st->uid = in->uid;
    st->gid = in->gid;
    st->rdev = in->rdev;
    st->dev = in->i_sb->s_dev_id;
    st->atime_sec = (s64)(in->atime / NSEC_PER_SEC);
    st->atime_nsec = in->atime % NSEC_PER_SEC;
    st->mtime_sec = (s64)(in->mtime / NSEC_PER_SEC);
    st->mtime_nsec = in->mtime % NSEC_PER_SEC;
    st->ctime_sec = (s64)(in->ctime / NSEC_PER_SEC);
    st->ctime_nsec = in->ctime % NSEC_PER_SEC;
    vfs_unlock();
}

/* A driver without fsync has no storage behind it, so there is nothing to do. */
int vfs_fsync_inode(struct vfs_inode *in)
{
    int rc;

    if (!in->i_ops->fsync)
        return 0;
    vfs_lock();
    rc = in->i_ops->fsync(in);
    vfs_unlock();
    return rc;
}

int vfs_truncate_inode(struct vfs_inode *in, u64 size)
{
    int rc;

    if (vfs_is_dir(in))
        return -EISDIR;
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    if (!in->i_ops->truncate)
        return -EACCES;
    vfs_lock();
    rc = in->i_ops->truncate(in, size);
    if (rc == 0)
        vfs_drop_privileges(in);
    vfs_unlock();
    return rc;
}

int vfs_fallocate_inode(struct vfs_inode *in, u32 mode, u64 off, u64 len)
{
    u32 type = in->mode & VFS_IFMT;
    int rc;

    if (type != VFS_IFREG)
        return type == VFS_IFDIR ? -EISDIR : type == VFS_IFIFO ? -ESPIPE : -ENODEV;
    if (!in->i_ops->fallocate)
        return -EOPNOTSUPP;
    vfs_lock();
    rc = in->i_ops->fallocate(in, mode, off, len);
    vfs_unlock();
    return rc;
}

int vfs_setattr(const struct vfs_path *path, const struct vfs_attr *request)
{
    struct vfs_inode *in = path->dentry->d_inode;
    struct vfs_attr copy = *request, *attr = &copy;
    int rc = vfs_may_write(path);

    /* A request to change nothing does not even change the ctime. */
    if (rc < 0 || !attr->valid)
        return rc;
    vfs_lock();
    rc = vfs_may_setattr(in, attr);
    if (rc < 0) {
        vfs_unlock();
        return rc;
    }
    if (attr->valid & VFS_ATTR_MODE)
        in->mode = (in->mode & VFS_IFMT) | (attr->mode & 07777);
    if (attr->valid & VFS_ATTR_UID)
        in->uid = attr->uid;
    if (attr->valid & VFS_ATTR_GID)
        in->gid = attr->gid;
    if (attr->valid & VFS_ATTR_ATIME)
        in->atime = attr->atime;
    if (attr->valid & VFS_ATTR_MTIME)
        in->mtime = attr->mtime;
    vfs_touch_ctime(in);
    if (in->i_ops->store)
        rc = in->i_ops->store(in, attr->valid & ~VFS_ATTR_NOW);
    vfs_unlock();
    return rc;
}
