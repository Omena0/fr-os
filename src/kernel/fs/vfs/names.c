/*
 * names.c - creating, removing and renaming, and changes to what a path names.
 */
#include <kstring.h>
#include <uapi/errno.h>
#include "internal.h"

/* Resolve everything before the last component of `path`, which must be a live
 * directory, and copy that component to `name`. Trailing slashes are ignored;
 * for "/" the name is empty. Returns a new reference in *parent. */
static int vfs_lookup_parent(struct vfs_dentry *base, const char *path,
                             struct vfs_dentry **parent,
                             char name[VFS_NAME_MAX + 1])
{
    struct vfs_dentry *pd = NULL;
    size_t end, start;
    int rc;

    if (!path || !*path)
        return -ENOENT;
    end = strlen(path);
    while (end && path[end - 1] == '/')
        end--;
    start = end;
    while (start && path[start - 1] != '/')
        start--;
    if (end - start > VFS_NAME_MAX)
        return -ENAMETOOLONG;

    if (start == 0) {
        rc = vfs_walk(*path == '/' ? "/" : ".", base, &pd, true);
    } else {
        char *dir = kmalloc(start + 1);

        if (!dir)
            return -ENOMEM;
        memcpy(dir, path, start);
        dir[start] = '\0';
        rc = vfs_walk(dir, base, &pd, true);
        kfree(dir, start + 1);
    }
    if (rc < 0)
        return rc;
    if (!vfs_is_dir(pd->d_inode))
        rc = -ENOTDIR;
    else if (!pd->d_inode->nlink)
        rc = -ENOENT;               /* removed, but still somebody's cwd */
    if (rc < 0) {
        vfs_dentry_put(pd);
        return rc;
    }
    memcpy(name, path + start, end - start);
    name[end - start] = '\0';
    *parent = pd;
    return 0;
}

/* "", "." and ".." name a directory that exists but is not an entry that can be
 * created, removed or renamed. */
static bool vfs_name_special(const char *name)
{
    return !*name || !strcmp(name, ".") || !strcmp(name, "..");
}

/*
 * Prepare to add `path`: *parent is its writable directory (referenced) and
 * `name` its new entry, which does not exist yet.
 */
static int vfs_prepare_new(struct vfs_dentry *base, const char *path,
                           struct vfs_dentry **parent,
                           char name[VFS_NAME_MAX + 1])
{
    struct vfs_dentry *pd, *old = NULL;
    int rc = vfs_lookup_parent(base, path, &pd, name);

    if (rc < 0)
        return rc;
    rc = vfs_name_special(name) ? -EEXIST : vfs_child(pd, name, &old);
    if (rc == 0) {
        vfs_dentry_put(old);
        rc = -EEXIST;
    } else if (rc == -ENOENT) {
        rc = vfs_may_write(pd->d_inode);
    }
    if (rc < 0) {
        vfs_dentry_put(pd);
        return rc;
    }
    *parent = pd;
    return 0;
}

int vfs_mkdir(const char *path, u32 mode)
{
    return vfs_mkdir_base(vfs_task_cwd_base(), path, mode);
}

int vfs_mkdir_base(struct vfs_dentry *base, const char *path, u32 mode)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    vfs_lock();
    rc = vfs_prepare_new(base, path, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;

        rc = dir->i_ops->mkdir ? dir->i_ops->mkdir(dir, name, mode) : -EACCES;
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

int vfs_creat_base(struct vfs_dentry *base, const char *path, u32 mode,
                   struct vfs_dentry **out)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    if (path && *path && path[strlen(path) - 1] == '/')
        return -EISDIR;
    vfs_lock();
    rc = vfs_prepare_new(base, path, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;
        struct vfs_inode *in = NULL;

        rc = dir->i_ops->create ? dir->i_ops->create(dir, name, mode, &in)
                                : -EACCES;
        /* While `in` is held, the driver finds it again with all that it has. */
        if (rc == 0)
            rc = vfs_child(pd, name, out);
        vfs_inode_put(in);
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

int vfs_symlink(const char *target, const char *linkpath)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    if (!*target)
        return -ENOENT;
    vfs_lock();
    rc = vfs_prepare_new(vfs_task_cwd_base(), linkpath, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;

        rc = dir->i_ops->symlink ? dir->i_ops->symlink(dir, name, target)
                                 : -EACCES;
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

/* link(2): create a new directory entry `newpath` that shares the inode of
 * `oldpath`. The old path is resolved (following symlinks, like POSIX); the
 * new entry goes through the new parent's driver. */
int vfs_link(const char *oldpath, const char *newpath)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *src = NULL, *pd = NULL;
    int rc;

    vfs_lock();
    rc = vfs_walk(oldpath, vfs_task_cwd_base(), &src, true);
    if (rc < 0)
        goto out;
    rc = vfs_prepare_new(vfs_task_cwd_base(), newpath, &pd, name);
    if (rc < 0)
        goto out;
    if (vfs_is_dir(src->d_inode))
        rc = -EPERM;
    else if (src->d_sb != pd->d_sb)
        rc = -EXDEV;
    else if (!pd->d_inode->i_ops->link)
        rc = -EACCES;
    else
        rc = pd->d_inode->i_ops->link(pd->d_inode, name, src->d_inode);
out:
    vfs_dentry_put(pd);
    vfs_dentry_put(src);
    vfs_unlock();
    return rc;
}

static int vfs_remove(struct vfs_dentry *base, const char *path, bool want_dir)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd = NULL, *d = NULL;
    const struct inode_ops *ops;
    int rc;

    vfs_lock();
    rc = vfs_lookup_parent(base, path, &pd, name);
    if (rc < 0)
        goto out;
    if (vfs_name_special(name)) {
        rc = !want_dir ? -EISDIR
           : !*name    ? -EBUSY
           : name[1]   ? -ENOTEMPTY    /* ".." holds at least this directory */
           : -EINVAL;
        goto out;
    }
    rc = vfs_child(pd, name, &d);
    if (rc < 0)
        goto out;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (d->d_flags & DCACHE_MOUNTED) {
        rc = -EBUSY;
        goto out;
    }
    if (vfs_is_dir(d->d_inode) != want_dir) {
        rc = want_dir ? -ENOTDIR : -EISDIR;
        goto out;
    }
    ops = pd->d_inode->i_ops;
    if (want_dir)
        rc = ops->rmdir ? ops->rmdir(pd->d_inode, name) : -EACCES;
    else
        rc = ops->unlink ? ops->unlink(pd->d_inode, name) : -EACCES;
    if (rc == 0)
        vfs_d_drop(d);
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    vfs_unlock();
    return rc;
}

int vfs_unlink(const char *path)
{
    return vfs_unlink_base(vfs_task_cwd_base(), path);
}

int vfs_unlink_base(struct vfs_dentry *base, const char *path)
{
    return vfs_remove(base, path, false);
}

int vfs_rmdir(const char *path)
{
    return vfs_rmdir_base(vfs_task_cwd_base(), path);
}

int vfs_rmdir_base(struct vfs_dentry *base, const char *path)
{
    return vfs_remove(base, path, true);
}

int vfs_rename(const char *oldpath, const char *newpath)
{
    return vfs_rename_base(vfs_task_cwd_base(), vfs_task_cwd_base(),
                           oldpath, newpath);
}

/* Whether renaming `src` to a name in `dir`, currently `dst` or NULL, is
 * allowed. Returns 0, or -errno. */
static int vfs_may_rename(const struct vfs_dentry *src,
                          const struct vfs_dentry *dir,
                          const struct vfs_dentry *dst)
{
    if ((src->d_flags | (dst ? dst->d_flags : 0)) & DCACHE_MOUNTED)
        return -EBUSY;
    /* A directory cannot move into itself or below. */
    for (const struct vfs_dentry *p = dir; p; p = p->d_parent)
        if (p == src)
            return -EINVAL;
    if (dst && vfs_is_dir(src->d_inode) != vfs_is_dir(dst->d_inode))
        return vfs_is_dir(dst->d_inode) ? -EISDIR : -ENOTDIR;
    return 0;
}

int vfs_rename_base(struct vfs_dentry *obase, struct vfs_dentry *nbase,
                    const char *oldpath, const char *newpath)
{
    char oname[VFS_NAME_MAX + 1], nname[VFS_NAME_MAX + 1];
    struct vfs_dentry *opd = NULL, *npd = NULL, *src = NULL, *dst = NULL;
    int rc;

    vfs_lock();
    rc = vfs_lookup_parent(obase, oldpath, &opd, oname);
    if (rc < 0)
        goto out;
    rc = vfs_lookup_parent(nbase, newpath, &npd, nname);
    if (rc < 0)
        goto out;
    if (vfs_name_special(oname) || vfs_name_special(nname)) {
        rc = -EBUSY;
        goto out;
    }
    rc = vfs_child(opd, oname, &src);
    if (rc < 0)
        goto out;
    rc = vfs_child(npd, nname, &dst);
    if (rc < 0 && rc != -ENOENT)
        goto out;
    if (opd->d_sb != npd->d_sb) {
        rc = -EXDEV;
        goto out;
    }
    rc = vfs_may_write(opd->d_inode);
    if (rc < 0)
        goto out;
    if (dst && dst->d_inode == src->d_inode)
        goto out;                   /* two names for one file: nothing to do */
    rc = vfs_may_rename(src, npd, dst);
    if (rc < 0)
        goto out;
    if (!opd->d_inode->i_ops->rename) {
        rc = -EACCES;
        goto out;
    }
    rc = opd->d_inode->i_ops->rename(opd->d_inode, oname, npd->d_inode, nname);
    if (rc == 0) {
        if (dst)
            vfs_d_drop(dst);
        vfs_d_move(src, npd, nname);
    }
out:
    vfs_dentry_put(dst);
    vfs_dentry_put(src);
    vfs_dentry_put(npd);
    vfs_dentry_put(opd);
    vfs_unlock();
    return rc;
}

int vfs_readlink(const char *path, char *buf, size_t size)
{
    struct vfs_dentry *d = NULL;
    int rc;

    vfs_lock();
    rc = vfs_walk(path, vfs_task_cwd_base(), &d, false);
    if (rc < 0)
        goto out;
    if ((d->d_inode->mode & VFS_IFMT) != VFS_IFLNK)
        rc = -EINVAL;
    else if (!d->d_inode->i_ops->readlink)
        rc = -EACCES;
    else
        rc = (int)d->d_inode->i_ops->readlink(d->d_inode, buf, size);
    vfs_dentry_put(d);
out:
    vfs_unlock();
    return rc;
}

int vfs_truncate_path(const char *path, u64 size)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_truncate_inode(d->d_inode, size);
    vfs_dentry_put(d);
    return rc;
}

int vfs_setattr_path(const char *path, const struct vfs_attr *attr)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_setattr_inode(d->d_inode, attr);
    vfs_dentry_put(d);
    return rc;
}
