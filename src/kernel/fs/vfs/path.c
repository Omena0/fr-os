/*
 * path.c - from a path to a dentry and back, and working directories.
 */
#include <kstring.h>
#include <process.h>
#include <sched.h>
#include <uapi/errno.h>
#include "internal.h"

/* The directory above `d`, crossing out of mounts. The root is its own parent.
 * Returns a new reference. */
static struct vfs_dentry *vfs_parent(struct vfs_dentry *d)
{
    struct vfs_dentry *cur = d;

    while (!cur->d_parent) {
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint)
            return vfs_dentry_get(d);
        cur = m->mnt_mountpoint;
    }
    return vfs_follow_mount(vfs_dentry_get(cur->d_parent));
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

/*
 * Resolve `path` from `base` (or the root, if it is absolute). When follow_final
 * is false, a symlink in the last component is returned itself (readlink and
 * lstat). A symlink restarts the loop on its expanded path instead of recursing,
 * so a chain of them costs no kernel stack.
 */
int vfs_walk(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out, bool follow_final)
{
    struct vfs_dentry *cur, *next;
    char name[VFS_NAME_MAX + 1];
    const char *p = path;
    char *expanded = NULL;
    int hops = 0;
    int rc = 0;

    if (!path || !*path || !vfs_root)
        return -ENOENT;
    cur = vfs_dentry_get(*path == '/' || !base ? vfs_root->mnt_root : base);

    for (;;) {
        size_t len = 0;

        while (*p == '/')
            p++;
        if (!*p)
            break;
        while (*p && *p != '/') {
            if (len == VFS_NAME_MAX) {
                rc = -ENAMETOOLONG;
                goto out;
            }
            name[len++] = *p++;
        }
        name[len] = '\0';
        while (*p == '/')
            p++;

        if (!vfs_is_dir(cur->d_inode)) {
            rc = -ENOTDIR;
            goto out;
        }
        if (!strcmp(name, "."))
            continue;
        if (!strcmp(name, "..")) {
            next = vfs_parent(cur);
        } else {
            rc = vfs_child(cur, name, &next);
            if (rc < 0)
                goto out;
            next = vfs_follow_mount(next);
        }

        if ((next->d_inode->mode & VFS_IFMT) == VFS_IFLNK &&
            (*p || follow_final)) {
            char *buf = NULL;

            rc = ++hops > VFS_SYMLINK_MAX
                 ? -ELOOP : vfs_expand_link(next->d_inode, p, &buf);
            vfs_dentry_put(next);
            if (rc < 0)
                goto out;
            kfree(expanded, VFS_PATH_MAX);
            p = expanded = buf;
            /* A relative target starts in the link's own directory: `cur`. */
            if (*p == '/') {
                vfs_dentry_put(cur);
                cur = vfs_dentry_get(vfs_root->mnt_root);
            }
            continue;
        }
        vfs_dentry_put(cur);
        cur = next;
    }

out:
    kfree(expanded, VFS_PATH_MAX);
    if (rc < 0)
        vfs_dentry_put(cur);
    else
        *out = cur;
    return rc;
}

int vfs_path_lookup(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out)
{
    int rc;

    vfs_lock();
    rc = vfs_walk(path, base, out, true);
    vfs_unlock();
    return rc;
}

/* Like vfs_path_lookup, but the final component is not dereferenced if it is a
 * symlink: the caller gets the link's own dentry (readlink/lstat). */
int vfs_path_lookup_nofollow(const char *path, struct vfs_dentry *base,
                             struct vfs_dentry **out)
{
    int rc;

    vfs_lock();
    rc = vfs_walk(path, base, out, false);
    vfs_unlock();
    return rc;
}

/* Resolve a path against a directory file descriptor, following the
 * openat/fstatat rules: AT_FDCWD uses the task's cwd; a directory fd uses its
 * dentry. Returns a new-ref base dentry via *base (caller puts it). */
int vfs_dirfd_base(int dirfd, struct vfs_dentry **base)
{
    struct task *t = current_task();
    struct file *f;

    *base = NULL;
    if (dirfd == AT_FDCWD) {
        *base = vfs_cwd();
        return 0;
    }
    f = fd_get(t, dirfd);
    if (!f)
        return -EBADF;
    /* POSIX: the dirfd must refer to a directory. */
    if (!vfs_file_is_fs(f) || !vfs_is_dir(f->dentry->d_inode)) {
        file_put(f);
        return -ENOTDIR;
    }
    *base = vfs_dentry_get(f->dentry);
    file_put(f);
    return 0;
}

static int vfs_d_path_locked(const struct vfs_dentry *d, char *buf,
                             size_t size)
{
    char stack[VFS_PATH_MAX];
    const struct vfs_dentry *cur = d;
    size_t len = 1;         /* the leading '/' */
    size_t components = 0;
    size_t pos;

    if (!buf || !size)
        return -EINVAL;

    /* First pass: length of "/" plus every component name plus a '/' between
     * neighbours. A mount root has no parent; climb through its mountpoint
     * (e.g. ramfs at /tmp resolves as /tmp/...) exactly like ".." does. */
    for (;;) {
        if (cur->d_parent) {
            len += strlen(cur->d_name) + (components ? 1 : 0);
            components++;
            cur = cur->d_parent;
            continue;
        }
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint) {
            /* The real root: its name "/" is the stack's leading slash and
             * there is nothing to its left, so it contributes no length. */
            break;
        }
        cur = m->mnt_mountpoint;
    }
    if (len >= sizeof(stack))
        return -ENAMETOOLONG;

    /* Second pass: fill from the end so the root component lands right
     * after '/'. */
    cur = d;
    pos = len;
    stack[len] = '\0';
    stack[0] = '/';
    for (;;) {
        if (cur->d_parent) {
            size_t nl = strlen(cur->d_name);

            pos -= nl;
            memcpy(stack + pos, cur->d_name, nl);
            if (pos > 1)
                stack[--pos] = '/';
            cur = cur->d_parent;
            continue;
        }
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint)
            break;
        cur = m->mnt_mountpoint;
    }

    if (size <= strlen(stack))
        return -ERANGE;
    strlcpy(buf, stack, size);
    return (int)strlen(buf);
}

int vfs_d_path(const struct vfs_dentry *d, char *buf, size_t size)
{
    int rc;

    vfs_lock();
    rc = vfs_d_path_locked(d, buf, size);
    vfs_unlock();
    return rc;
}

/* ------------------------------------------------------------- cwd ------ */

struct vfs_dentry *vfs_task_cwd_base(void)
{
    struct task *t = current_task();

    if (!t || !t->cwd_dentry)
        return vfs_root ? vfs_root->mnt_root : NULL;
    return t->cwd_dentry;
}

struct vfs_dentry *vfs_cwd(void)
{
    return vfs_dentry_get(vfs_task_cwd_base());
}

int vfs_set_cwd(const char *path)
{
    struct task *t = current_task();
    struct vfs_dentry *d = NULL;
    int rc;

    if (!t)
        return -ESRCH;
    rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);
    if (rc < 0)
        return rc;
    if (!vfs_is_dir(d->d_inode)) {
        vfs_dentry_put(d);
        return -ENOTDIR;
    }
    vfs_dentry_put(t->cwd_dentry);
    t->cwd_dentry = d;
    return 0;
}

/* fchdir(2): adopt an already-resolved directory dentry (a reference moves
 * in from the caller) as the task's cwd. Takes ownership of `d` even on the
 * error path. */
int vfs_set_cwd_dentry(struct vfs_dentry *d)
{
    struct task *t = current_task();

    if (!t) {
        vfs_dentry_put(d);
        return -ESRCH;
    }
    if (!d || !d->d_inode || !vfs_is_dir(d->d_inode)) {
        vfs_dentry_put(d);
        return -ENOTDIR;
    }
    vfs_dentry_put(t->cwd_dentry);
    t->cwd_dentry = d;
    return 0;
}

int vfs_getcwd(char *buf, size_t size)
{
    struct vfs_dentry *base = vfs_task_cwd_base();

    if (!base)
        return -ENOENT;
    return vfs_d_path(base, buf, size);
}
