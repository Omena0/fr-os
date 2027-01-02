/*
 * names.c - creating, removing and renaming.
 */
#include <kstring.h>
#include <uapi/errno.h>
#include "internal.h"

/* Resolve everything before the last component of `path`, which must be a live
 * directory, and copy that component to `name`. Trailing slashes are ignored;
 * for "/" the name is empty. Returns a new reference in *parent. */
static int lookup_parent(const struct vfs_path *base, const char *path,
                         struct vfs_path *parent, char name[VFS_NAME_MAX + 1])
{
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
        rc = vfs_walk(base, *path == '/' ? "/" : ".", true, parent);
    } else {
        char *dir = kmalloc(start + 1);

        if (!dir)
            return -ENOMEM;
        memcpy(dir, path, start);
        dir[start] = '\0';
        rc = vfs_walk(base, dir, true, parent);
        kfree(dir, start + 1);
    }
    if (rc < 0)
        return rc;
    if (!vfs_is_dir(parent->dentry->d_inode))
        rc = -ENOTDIR;
    else if (!parent->dentry->d_inode->nlink)
        rc = -ENOENT;               /* removed, but still somebody's cwd */
    if (rc < 0)
        vfs_path_put(parent);
    memcpy(name, path + start, end - start);
    name[end - start] = '\0';
    return rc;
}

/* "", "." and ".." name a directory that exists but is not an entry that can be
 * created, removed or renamed. */
static bool is_special(const char *name)
{
    return !*name || !strcmp(name, ".") || !strcmp(name, "..");
}

/*
 * Prepare to add `path`: *parent is its writable directory (referenced) and
 * `name` its new entry, which does not exist yet.
 */
static int prepare_new(const struct vfs_path *base, const char *path,
                       struct vfs_path *parent, char name[VFS_NAME_MAX + 1])
{
    struct vfs_dentry *old = NULL;
    int rc = lookup_parent(base, path, parent, name);

    if (rc < 0)
        return rc;
    rc = is_special(name) ? -EEXIST : vfs_child(parent->dentry, name, &old);
    if (rc == 0) {
        vfs_dentry_put(old);
        rc = -EEXIST;
    } else if (rc == -ENOENT) {
        rc = vfs_may_write(parent);
        if (rc == 0)
            rc = vfs_may_change_names(parent->dentry->d_inode, NULL);
    }
    if (rc < 0)
        vfs_path_put(parent);
    else
        vfs_d_expect(parent->dentry, name);
    return rc;
}

int vfs_mkdir(const struct vfs_path *base, const char *path, u32 mode)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path parent;
    int rc;

    vfs_lock();
    rc = prepare_new(base, path, &parent, name);
    if (rc == 0) {
        struct vfs_inode *dir = parent.dentry->d_inode;

        rc = dir->i_ops->mkdir ? dir->i_ops->mkdir(dir, name, mode) : -EACCES;
        vfs_path_put(&parent);
    }
    vfs_unlock();
    return rc;
}

/* Create a file, and return it in *out with a reference. */
int vfs_create(const struct vfs_path *base, const char *path, u32 mode,
               struct vfs_path *out)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path parent;
    int rc;

    if (path && *path && path[strlen(path) - 1] == '/')
        return -EISDIR;
    vfs_lock();
    rc = prepare_new(base, path, &parent, name);
    if (rc == 0) {
        struct vfs_inode *dir = parent.dentry->d_inode;
        struct vfs_inode *in = NULL;
        struct vfs_dentry *d;

        rc = dir->i_ops->create ? dir->i_ops->create(dir, name, mode, &in) : -EACCES;
        /* While `in` is held, the driver finds it again with all that it has. */
        if (rc == 0)
            rc = vfs_child(parent.dentry, name, &d);
        if (rc == 0) {
            *out = (struct vfs_path){ parent.mnt, d };
            *out = vfs_path_get(out);
            vfs_dentry_put(d);
        }
        vfs_inode_put(in);
        vfs_path_put(&parent);
    }
    vfs_unlock();
    return rc;
}

int vfs_mknod(const struct vfs_path *base, const char *path, u32 mode, u32 rdev)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path parent;
    int rc;

    vfs_lock();
    rc = prepare_new(base, path, &parent, name);
    if (rc == 0) {
        struct vfs_inode *dir = parent.dentry->d_inode;

        rc = dir->i_ops->mknod ? dir->i_ops->mknod(dir, name, mode, rdev) : -EPERM;
        vfs_path_put(&parent);
    }
    vfs_unlock();
    return rc;
}

int vfs_symlink(const char *target, const struct vfs_path *base, const char *path)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path parent;
    int rc;

    if (!*target)
        return -ENOENT;
    vfs_lock();
    rc = prepare_new(base, path, &parent, name);
    if (rc == 0) {
        struct vfs_inode *dir = parent.dentry->d_inode;

        rc = dir->i_ops->symlink ? dir->i_ops->symlink(dir, name, target) : -EACCES;
        vfs_path_put(&parent);
    }
    vfs_unlock();
    return rc;
}

/* link(2): another name for the file at `oldpath`. Links are followed, as POSIX
 * allows. Both names have to be in the same mount, as for rename. */
int vfs_link(const struct vfs_path *obase, const char *oldpath,
             const struct vfs_path *nbase, const char *newpath)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path src = { 0 }, parent = { 0 };
    struct vfs_inode *dir;
    int rc;

    vfs_lock();
    rc = vfs_walk(obase, oldpath, true, &src);
    if (rc == 0)
        rc = prepare_new(nbase, newpath, &parent, name);
    if (rc < 0)
        goto out;
    dir = parent.dentry->d_inode;
    if (vfs_is_dir(src.dentry->d_inode))
        rc = -EPERM;
    else if (src.mnt != parent.mnt)
        rc = -EXDEV;
    else if (vfs_may_link(src.dentry->d_inode) < 0)
        rc = -EPERM;
    else if (!dir->i_ops->link)
        rc = -EACCES;
    else
        rc = dir->i_ops->link(dir, name, src.dentry->d_inode);
out:
    vfs_path_put(&parent);
    vfs_path_put(&src);
    vfs_unlock();
    return rc;
}

static int remove_name(const struct vfs_path *base, const char *path, bool want_dir)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_path parent = { 0 };
    struct vfs_dentry *d = NULL;
    struct vfs_inode *dir;
    int rc;

    vfs_lock();
    rc = lookup_parent(base, path, &parent, name);
    if (rc < 0)
        goto out;
    if (is_special(name)) {
        rc = !want_dir ? -EISDIR
           : !*name    ? -EBUSY
           : name[1]   ? -ENOTEMPTY    /* ".." holds at least this directory */
           : -EINVAL;
        goto out;
    }
    rc = vfs_child(parent.dentry, name, &d);
    if (rc == 0)
        rc = vfs_may_write(&parent);
    if (rc == 0)
        rc = vfs_may_change_names(parent.dentry->d_inode, d->d_inode);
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
    dir = parent.dentry->d_inode;
    if (want_dir)
        rc = dir->i_ops->rmdir ? dir->i_ops->rmdir(dir, name) : -EACCES;
    else
        rc = dir->i_ops->unlink ? dir->i_ops->unlink(dir, name) : -EACCES;
    if (rc == 0)
        vfs_d_drop(d);
out:
    vfs_dentry_put(d);
    vfs_path_put(&parent);
    vfs_unlock();
    return rc;
}

int vfs_unlink(const struct vfs_path *base, const char *path)
{
    return remove_name(base, path, false);
}

int vfs_rmdir(const struct vfs_path *base, const char *path)
{
    return remove_name(base, path, true);
}

/* Whether renaming `src` to a name in `dir`, currently `dst` or NULL, is
 * allowed. Returns 0, or -errno. */
static int may_rename(const struct vfs_dentry *src, const struct vfs_dentry *dir,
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

int vfs_rename(const struct vfs_path *obase, const char *oldpath,
               const struct vfs_path *nbase, const char *newpath)
{
    char oname[VFS_NAME_MAX + 1], nname[VFS_NAME_MAX + 1];
    struct vfs_path from = { 0 }, to = { 0 };
    struct vfs_dentry *src = NULL, *dst = NULL;
    struct vfs_inode *dir;
    int rc;

    vfs_lock();
    rc = lookup_parent(obase, oldpath, &from, oname);
    if (rc == 0)
        rc = lookup_parent(nbase, newpath, &to, nname);
    if (rc < 0)
        goto out;
    if (is_special(oname) || is_special(nname)) {
        rc = -EBUSY;
        goto out;
    }
    rc = vfs_child(from.dentry, oname, &src);
    if (rc < 0)
        goto out;
    rc = vfs_child(to.dentry, nname, &dst);
    if (rc < 0 && rc != -ENOENT)
        goto out;
    rc = from.mnt != to.mnt ? -EXDEV : vfs_may_write(&from);
    if (rc < 0)
        goto out;
    if (dst && dst->d_inode == src->d_inode)
        goto out;                   /* two names for one file: nothing to do */
    rc = vfs_may_change_names(from.dentry->d_inode, src->d_inode);
    if (rc == 0)
        rc = vfs_may_change_names(to.dentry->d_inode, dst ? dst->d_inode : NULL);
    /* In another directory, its ".." changes. */
    if (rc == 0 && from.dentry != to.dentry && vfs_is_dir(src->d_inode))
        rc = vfs_permission(src->d_inode, W_OK);
    if (rc == 0)
        rc = may_rename(src, to.dentry, dst);
    if (rc < 0)
        goto out;
    vfs_d_expect(to.dentry, nname);
    dir = from.dentry->d_inode;
    rc = dir->i_ops->rename
         ? dir->i_ops->rename(dir, oname, to.dentry->d_inode, nname) : -EACCES;
    if (rc == 0) {
        if (dst)
            vfs_d_drop(dst);
        vfs_d_move(src, to.dentry, nname);
    }
out:
    vfs_dentry_put(dst);
    vfs_dentry_put(src);
    vfs_path_put(&to);
    vfs_path_put(&from);
    vfs_unlock();
    return rc;
}

/* The target of the symbolic link `path`. Returns its length. */
int vfs_readlink(const struct vfs_path *path, char *buf, size_t size)
{
    struct vfs_inode *in = path->dentry->d_inode;
    int rc;

    if ((in->mode & VFS_IFMT) != VFS_IFLNK)
        return -EINVAL;
    if (!in->i_ops->readlink)
        return -EACCES;
    vfs_lock();
    rc = (int)in->i_ops->readlink(in, buf, size);
    vfs_unlock();
    return rc;
}
