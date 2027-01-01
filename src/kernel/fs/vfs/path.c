/*
 * path.c - from a path to a dentry and back, and working directories.
 */
#include <kstring.h>
#include <process.h>
#include <sched.h>
#include <uapi/errno.h>
#include "internal.h"

/* Move on to the directory above, out of a mount if this is its root. The root of
 * everything is its own parent, and so is that of a mount that is not in the tree. */
static void path_up(struct vfs_path *path)
{
    struct vfs_path up = *path;

    while (up.dentry == up.mnt->mnt_root && up.mnt->mnt_on.dentry)
        up = up.mnt->mnt_on;
    if (up.dentry == up.mnt->mnt_root || !up.dentry->d_parent)
        return;
    up.dentry = up.dentry->d_parent;
    up = vfs_path_get(&up);
    vfs_path_put(path);
    *path = up;
    vfs_follow_mounts(path);
}

/* Move on to `name` in the directory. */
static int path_down(const struct vfs_path *dir, const char *name, struct vfs_path *out)
{
    struct vfs_dentry *d;
    int rc = vfs_child(dir->dentry, name, &d);

    if (rc < 0)
        return rc;
    *out = (struct vfs_path){ dir->mnt, d };
    *out = vfs_path_get(out);
    vfs_dentry_put(d);
    vfs_follow_mounts(out);
    return 0;
}

static struct vfs_path path_root(void)
{
    struct vfs_path root = { vfs_root, vfs_root->mnt_root };

    root = vfs_path_get(&root);
    vfs_follow_mounts(&root);
    return root;
}

static struct vfs_path path_start(const struct vfs_path *base, const char *path)
{
    struct task *t = current_task();

    if (*path != '/' && base && base->dentry)
        return vfs_path_get(base);
    if (*path != '/' && t && t->cwd.dentry)
        return vfs_path_get(&t->cwd);
    return path_root();
}

/* Build the path that replaces a symlink: its target, then `rest`. The result
 * is a VFS_PATH_MAX kmalloc buffer. */
static int vfs_expand_link(struct vfs_inode *link, const char *rest, char **out)
{
    size_t rest_len = strlen(rest);
    ssize_t n;
    char *buf;

    if (!link->i_ops->readlink)
        return -EACCES;
    buf = kmalloc(VFS_PATH_MAX);
    if (!buf)
        return -ENOMEM;
    n = link->i_ops->readlink(link, buf, VFS_PATH_MAX - 1);
    if (n == 0)
        n = -ENOENT;
    else if (n > 0 && (size_t)n + 1 + rest_len >= VFS_PATH_MAX)
        n = -ENAMETOOLONG;
    if (n < 0) {
        kfree(buf, VFS_PATH_MAX);
        return (int)n;
    }
    buf[n] = '/';
    memcpy(buf + n + 1, rest, rest_len + 1);
    if (!rest_len)
        buf[n] = '\0';
    *out = buf;
    return 0;
}

static int jump(struct vfs_inode *link, struct vfs_path *out)
{
    return link->i_ops->follow ? link->i_ops->follow(link, out) : -EOPNOTSUPP;
}

/* Take the next component off *path. Returns its length, 0 at the end, or an error. */
static int next_name(const char **path, char name[VFS_NAME_MAX + 1])
{
    const char *p = *path;
    int len = 0;

    while (*p == '/')
        p++;
    while (*p && *p != '/') {
        if (len == VFS_NAME_MAX)
            return -ENAMETOOLONG;
        name[len++] = *p++;
    }
    name[len] = '\0';
    while (*p == '/')
        p++;
    *path = p;
    return len;
}

/*
 * A symlink restarts the loop on its expanded path instead of recursing, so a chain of
 * them costs no kernel stack.
 */
int vfs_walk(const struct vfs_path *base, const char *path, bool follow_final,
             struct vfs_path *out)
{
    struct vfs_path cur, next;
    char name[VFS_NAME_MAX + 1];
    const char *p = path;
    char *expanded = NULL;
    int hops = 0;
    int rc;

    if (!path || !*path || !vfs_root)
        return -ENOENT;
    cur = path_start(base, path);

    while ((rc = next_name(&p, name)) > 0) {
        if (!vfs_is_dir(cur.dentry->d_inode)) {
            rc = -ENOTDIR;
            break;
        }
        if (!strcmp(name, "."))
            continue;
        if (!strcmp(name, "..")) {
            path_up(&cur);
            continue;
        }
        rc = vfs_permission(cur.dentry->d_inode, X_OK);
        if (rc < 0)
            break;
        rc = path_down(&cur, name, &next);
        if (rc < 0)
            break;

        if ((next.dentry->d_inode->mode & VFS_IFMT) == VFS_IFLNK && (*p || follow_final)) {
            char *buf = NULL;

            struct vfs_path target;

            rc = ++hops > VFS_SYMLINK_MAX ? -ELOOP
                                          : jump(next.dentry->d_inode, &target);
            if (rc == 0) {
                vfs_path_put(&next);
                vfs_path_put(&cur);
                cur = target;
                continue;
            }
            if (rc == -EOPNOTSUPP)
                rc = vfs_expand_link(next.dentry->d_inode, p, &buf);
            vfs_path_put(&next);
            if (rc < 0)
                break;
            kfree(expanded, VFS_PATH_MAX);
            p = expanded = buf;
            /* A relative target starts in the link's own directory: `cur`. */
            if (*p == '/') {
                vfs_path_put(&cur);
                cur = path_root();
            }
            continue;
        }
        vfs_path_put(&cur);
        cur = next;
    }
    kfree(expanded, VFS_PATH_MAX);
    if (rc < 0)
        vfs_path_put(&cur);
    else
        *out = cur;
    return rc;
}

int vfs_lookup(const struct vfs_path *base, const char *path, bool follow,
               struct vfs_path *out)
{
    int rc;

    vfs_lock();
    rc = vfs_walk(base, path, follow, out);
    vfs_unlock();
    return rc;
}

int vfs_dirfd_path(int dirfd, struct vfs_path *out)
{
    struct file *f;
    int rc = 0;

    *out = (struct vfs_path){ 0 };
    if (dirfd == AT_FDCWD)
        return 0;
    f = fd_get(current_task(), dirfd);
    if (!f)
        return -EBADF;
    if (vfs_file_is_fs(f) && vfs_is_dir(f->path.dentry->d_inode))
        *out = vfs_path_get(&f->path);
    else
        rc = -ENOTDIR;
    file_put(f);
    return rc;
}

/* Write the path to the end of `buf`. Returns where it begins, or an error. */
static int path_build(struct vfs_path at, char *buf, size_t size)
{
    size_t pos = size - 1;

    buf[pos] = '\0';
    for (;;) {
        size_t len;

        if (at.dentry == at.mnt->mnt_root) {
            if (!at.mnt->mnt_on.dentry)
                break;
            at = at.mnt->mnt_on;
            continue;
        }
        if (!at.dentry->d_parent)
            return -ENOENT;         /* moved out of what the mount shows */
        len = strlen(at.dentry->d_name);
        if (len + 1 > pos)
            return -ENAMETOOLONG;
        pos -= len;
        memcpy(buf + pos, at.dentry->d_name, len);
        buf[--pos] = '/';
        at.dentry = at.dentry->d_parent;
    }
    if (at.mnt != vfs_root)
        return -ENOENT;             /* unmounted with MNT_DETACH */
    if (pos == size - 1)
        buf[--pos] = '/';
    return (int)pos;
}

/* Returns the length, or -ENOENT for a place that no path leads to. */
int vfs_d_path(const struct vfs_path *path, char *buf, size_t size)
{
    char *whole = kmalloc(VFS_PATH_MAX);
    int rc;

    if (!whole)
        return -ENOMEM;
    vfs_lock();
    rc = path_build(*path, whole, VFS_PATH_MAX);
    vfs_unlock();
    if (rc >= 0) {
        size_t len = VFS_PATH_MAX - 1 - (size_t)rc;

        if (len < size)
            memcpy(buf, whole + rc, len + 1);
        rc = len < size ? (int)len : -ERANGE;
    }
    kfree(whole, VFS_PATH_MAX);
    return rc;
}

/* ------------------------------------------------------- working directory -- */

int vfs_set_cwd(const struct vfs_path *path)
{
    struct task *t = current_task();
    struct vfs_path old;

    if (!vfs_is_dir(path->dentry->d_inode))
        return -ENOTDIR;
    if (vfs_permission(path->dentry->d_inode, X_OK) < 0)
        return -EACCES;
    vfs_lock();                 /* procfs may be looking at it */
    old = t->cwd;
    t->cwd = vfs_path_get(path);
    vfs_path_put(&old);
    vfs_unlock();
    return 0;
}

int vfs_getcwd(char *buf, size_t size)
{
    struct vfs_path cwd;
    int rc = vfs_lookup(NULL, ".", true, &cwd);

    if (rc < 0)
        return rc;
    rc = cwd.dentry->d_inode->nlink ? vfs_d_path(&cwd, buf, size) : -ENOENT;
    vfs_path_put(&cwd);
    return rc;
}
