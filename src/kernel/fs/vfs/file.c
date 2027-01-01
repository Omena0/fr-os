/*
 * file.c - open files.
 */
#include <kstring.h>
#include <process.h>
#include <uapi/errno.h>
#include "internal.h"

/* Open a resolved dentry as a file. The file keeps one reference each on the
 * inode (file_alloc's private) and the dentry, both released by vfs_file_ops
 * on close. A device gives a file of its own instead. */
int vfs_open_dentry(struct vfs_dentry *d, u32 flags, struct file **out)
{
    struct vfs_inode *in = d->d_inode;
    struct file *f;
    int rc;

    if (in->i_ops->open) {
        vfs_lock();
        rc = in->i_ops->open(in, flags, out);
        vfs_unlock();
        return rc;
    }
    if (!in->i_fops)
        return -ENXIO;
    if (in->i_ops->prepare) {
        vfs_lock();
        rc = in->i_ops->prepare(in, flags);
        vfs_unlock();
        if (rc < 0)
            return rc;
    }
    f = file_alloc(in->i_fops, in, flags);
    if (!f)
        return -ENOMEM;
    vfs_inode_get(in);
    f->ino = in->ino;
    f->dentry = vfs_dentry_get(d);
    *out = f;
    return 0;
}

bool vfs_file_is_fs(const struct file *f)
{
    return f && f->dentry;
}

struct vfs_inode *vfs_file_inode(const struct file *f)
{
    if (!f)
        return NULL;
    if (f->dentry)
        return f->dentry->d_inode;
    return (struct vfs_inode *)f->private;
}

/* The file holds two references opened by vfs_open_*: one on the inode
 * (file_alloc's private) and one on the dentry it was opened through. Both
 * must be dropped here; the dentry's own put releases the inode reference it
 * holds. */

int vfs_file_release(struct file *f)
{
    struct vfs_inode *in = f->private;

    vfs_dentry_put(f->dentry);
    vfs_inode_put(in);
    f->dentry = NULL;
    f->private = NULL;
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

    if (!in || !in->i_ops->read)
        return -EBADF;
    if (vfs_is_dir(in))
        return -EISDIR;
    vfs_lock();
    n = in->i_ops->read(in, f->f_pos, buf, count);
    if (n > 0)
        vfs_accessed(in);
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
    /* Under the lock, so two appenders cannot pick the same offset. */
    if (__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_APPEND) {
        vfs_refresh(in);
        f->f_pos = in->size;
    }
    n = in->i_ops->write(in, f->f_pos, buf, count);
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

static int vfs_file_readdir(struct file *f, struct kdirent *out, size_t cap)
{
    struct vfs_inode *in = vfs_file_inode(f);
    int rc;

    if (!in || !vfs_is_dir(in) || !in->i_ops->readdir)
        return -ENOTDIR;
    vfs_lock();
    rc = in->i_ops->readdir(in, &f->f_pos, out, cap);
    if (rc > 0)
        vfs_accessed(in);
    vfs_unlock();
    return rc;
}

const struct file_ops vfs_file_ops = {
    .read    = vfs_file_read,
    .write   = vfs_file_write,
    .stat    = vfs_file_stat,
    .readdir = vfs_file_readdir,
    .release = vfs_file_release,
};

/* Read a whole regular file into a kmalloc buffer of max(*size, 1) bytes. The
 * lock is dropped between chunks so a large program does not hold off every
 * other task; a file that changes meanwhile fails rather than coming up short. */
#define VFS_READ_CHUNK (64u * 1024u)

int vfs_read_all_path(const char *path, void **buf, size_t *size)
{
    struct vfs_dentry *d = NULL;
    struct vfs_inode *in;
    size_t len, done = 0;
    u8 *p;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    in = d->d_inode;
    if ((in->mode & VFS_IFMT) != VFS_IFREG || !in->i_ops->read) {
        rc = -EISDIR;
        goto out;
    }
    len = (size_t)in->size;
    p = kmalloc(len ? len : 1);
    if (!p) {
        rc = -ENOMEM;
        goto out;
    }
    while (done < len) {
        size_t n = len - done > VFS_READ_CHUNK ? VFS_READ_CHUNK : len - done;
        ssize_t got;

        vfs_lock();
        got = in->i_ops->read(in, done, p + done, n);
        vfs_unlock();
        if (got <= 0) {
            kfree(p, len);
            rc = got < 0 ? (int)got : -EIO;
            goto out;
        }
        done += (size_t)got;
    }
    *buf = p;
    *size = len;
out:
    vfs_dentry_put(d);
    return rc;
}
