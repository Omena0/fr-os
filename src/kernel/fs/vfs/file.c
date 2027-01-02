/*
 * file.c - open files.
 */
#include <devfs.h>
#include <export.h>
#include <kstring.h>
#include <limits.h>
#include <pipe.h>
#include <process.h>
#include <uapi/errno.h>
#include "internal.h"

static bool is_writable(u32 flags)
{
    return (flags & O_ACCMODE) != O_RDONLY;
}

static void count_writer(const struct vfs_path *path, int change)
{
    vfs_lock();
    path->mnt->mnt_writers += (u32)change;
    path->mnt->mnt_sb->s_writers += (u32)change;
    vfs_unlock();
}

static bool is_device(const struct vfs_inode *in)
{
    u32 type = in->mode & VFS_IFMT;

    return type == VFS_IFCHR || type == VFS_IFBLK;
}

/* Open a device, which gives a file of its own. Outside of /dev, it is only a number. */
static int open_device(const struct vfs_path *path, u32 flags, struct file **out)
{
    struct vfs_inode *in = path->dentry->d_inode;
    int rc;

    if (path->mnt->mnt_flags & MS_NODEV)
        return -EACCES;
    vfs_lock();
    rc = in->i_ops->open ? in->i_ops->open(in, flags, out)
                         : devfs_open_number(in->rdev, in->mode, flags, out);
    vfs_unlock();
    return rc;
}

/* The file keeps the path, and with it the inode. */
int vfs_open_path(const struct vfs_path *path, u32 flags, struct file **out)
{
    struct vfs_inode *in = path->dentry->d_inode;
    struct file *f;
    int rc = 0;

    if (in->i_ops->open || is_device(in))
        return open_device(path, flags, out);
    if ((in->mode & VFS_IFMT) == VFS_IFIFO)
        return pipe_open(path, flags, out);
    if (!in->i_fops || (in->mode & VFS_IFMT) == VFS_IFSOCK)
        return -ENXIO;
    vfs_lock();
    if (is_writable(flags))
        rc = vfs_may_write(path);
    if (rc == 0 && in->i_ops->prepare)
        rc = in->i_ops->prepare(in, flags);
    f = rc == 0 ? file_alloc(in->i_fops, NULL, flags) : NULL;
    if (f) {
        f->ino = in->ino;
        f->path = vfs_path_get(path);
        if (is_writable(flags))
            count_writer(path, 1);
    }
    vfs_unlock();
    if (rc < 0)
        return rc;
    *out = f;
    return f ? 0 : -ENOMEM;
}

bool vfs_file_is_fs(const struct file *f)
{
    return f && f->path.dentry;
}

struct vfs_inode *vfs_file_inode(const struct file *f)
{
    return vfs_file_is_fs(f) ? f->path.dentry->d_inode : NULL;
}

static int vfs_file_release(struct file *f)
{
    if (is_writable(f->f_flags))
        count_writer(&f->path, -1);
    vfs_path_put(&f->path);
    return 0;
}

/* ---------------------------------------------- generic file operations ---- */

/* The shared file layer every filesystem driver uses. An open file is served
 * entirely through the inode's i_ops, so a driver only has to fill the inode
 * operation table; the file-level read/write/stat/readdir below are the same
 * for all of them. The caller holds pos_lock, which orders before
 * vfs_lock(). */

static ssize_t vfs_file_read(struct file *f, void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in)
        return -EBADF;
    if (vfs_is_dir(in))
        return -EISDIR;
    if (!in->i_ops->read)
        return -EBADF;
    vfs_lock();
    n = in->i_ops->read(in, f->f_pos, buf, count);
    if (n > 0)
        vfs_accessed(&f->path);
    vfs_unlock();
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static ssize_t vfs_file_write(struct file *f, const void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in || !in->i_ops->write)
        return -EROFS;
    vfs_lock();
    pagecache_balance();
    /* Under the lock, so two appenders cannot pick the same offset. */
    if (__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_APPEND) {
        vfs_refresh(in);
        f->f_pos = in->size;
    }
    n = limits_check_write(in, f->f_pos, &count);
    if (n < 0) {
        vfs_unlock();
        limits_file_too_large();
        return n;
    }
    n = in->i_ops->write(in, f->f_pos, buf, count);
    if (n > 0)
        vfs_drop_privileges(in);
    if (n > 0 && (f->path.mnt->mnt_flags & MS_SYNCHRONOUS)) {
        int rc = vfs_fsync_inode(in);

        if (rc < 0)
            n = rc;
    }
    vfs_unlock();
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static int vfs_file_stat(struct file *f, struct kstat *st)
{
    struct vfs_inode *in = vfs_file_inode(f);

    if (!in)
        return -EBADF;
    vfs_stat_inode(in, st);
    return 0;
}

/* What readdir of a filesystem with VFS_NO_DOTS leaves out. The position is then that of the
 * filesystem and DOTS more. */
#define DOTS 2

static int read_dot(struct file *f, struct kdirent *out, size_t cap)
{
    static const char names[DOTS][3] = { ".", ".." };
    size_t length = (size_t)f->f_pos + 1;
    struct vfs_dentry *dir = f->path.dentry;

    if (sizeof(*out) + length + 1 > cap)
        return -EINVAL;
    if (length == 2 && dir->d_parent)
        dir = dir->d_parent;
    *out = (struct kdirent){
        .d_ino = dir->d_inode->ino,
        .d_off = (s64)length,
        .d_reclen = (u16)(sizeof(*out) + length),
        .d_type = VFS_IFDIR >> 12,
        .d_namlen = (u8)length,
    };
    memcpy(out->d_name, names[f->f_pos], length + 1);
    f->f_pos++;
    return 1;
}

static int read_after_dots(struct file *f, struct vfs_inode *in, struct kdirent *out, size_t cap)
{
    u64 at = f->f_pos - DOTS;
    int rc = in->i_ops->readdir(in, &at, out, cap);

    f->f_pos = at + DOTS;
    if (rc > 0)
        out->d_off += DOTS;
    return rc;
}

static int vfs_file_readdir(struct file *f, struct kdirent *out, size_t cap)
{
    struct vfs_inode *in = vfs_file_inode(f);
    int rc;

    if (!in || !vfs_is_dir(in) || !in->i_ops->readdir)
        return -ENOTDIR;
    vfs_lock();
    if (!(in->i_sb->s_flags & VFS_NO_DOTS))
        rc = in->i_ops->readdir(in, &f->f_pos, out, cap);
    else if (f->f_pos < DOTS)
        rc = read_dot(f, out, cap);
    else
        rc = read_after_dots(f, in, out, cap);
    if (rc > 0)
        vfs_accessed(&f->path);
    vfs_unlock();
    return rc;
}

static u64 vfs_file_size(struct file *f)
{
    return vfs_inode_size(vfs_file_inode(f));
}

static int vfs_file_fsync(struct file *f)
{
    return vfs_fsync_inode(vfs_file_inode(f));
}

static int vfs_file_mmap(struct file *f, u64 len, bool shared, struct file **out)
{
    struct vfs_inode *in = vfs_file_inode(f);

    (void)len, (void)shared;
    if ((in->mode & VFS_IFMT) != VFS_IFREG ||
        (!in->i_ops->read_pages && !in->i_ops->make_writable))
        return -ENODEV;
    vfs_lock();
    if (in->i_sb->s_flags & VFS_SHARED) {
        vfs_refresh(in);
        pagecache_forget(in);
    }
    vfs_accessed(&f->path);
    vfs_unlock();
    file_get(f);
    *out = f;
    return 0;
}

const struct file_ops vfs_file_ops = {
    .read    = vfs_file_read,
    .write   = vfs_file_write,
    .stat    = vfs_file_stat,
    .readdir = vfs_file_readdir,
    .size    = vfs_file_size,
    .fsync   = vfs_file_fsync,
    .mmap    = vfs_file_mmap,
    .release = vfs_file_release,
};
EXPORT_SYMBOL(vfs_file_ops);

/* Read a whole regular file into a kmalloc buffer of max(*size, 1) bytes. The
 * lock is dropped between chunks so a large program does not hold off every
 * other task; a file that changes meanwhile fails rather than coming up short. */
#define VFS_READ_CHUNK (64u * 1024u)

int vfs_read_all(struct vfs_inode *in, void **buf, size_t *size)
{
    size_t len = (size_t)vfs_inode_size(in), done = 0;
    u8 *p;

    if ((in->mode & VFS_IFMT) != VFS_IFREG || !in->i_ops->read)
        return -EISDIR;
    p = kmalloc(len ? len : 1);
    if (!p)
        return -ENOMEM;
    while (done < len) {
        ssize_t got;

        vfs_lock();
        got = in->i_ops->read(in, done, p + done, MIN(len - done, (size_t)VFS_READ_CHUNK));
        vfs_unlock();
        if (got <= 0) {
            kfree(p, len);
            return got < 0 ? (int)got : -EIO;
        }
        done += (size_t)got;
    }
    *buf = p;
    *size = len;
    return 0;
}
