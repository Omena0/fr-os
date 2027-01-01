/*
 * dentry.c - the cache of names.
 */
#include <kstring.h>
#include <uapi/errno.h>
#include "internal.h"

/* Build a dentry, taking a reference on `in` and on `parent`; the caller owns
 * the result. Drivers use it for their root dentry. */
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent)
{
    struct vfs_dentry *d = kmalloc_zeroed(sizeof(*d));

    if (!d)
        return NULL;
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    d->d_inode = vfs_inode_get(in);
    d->d_sb = in->i_sb;
    refcount_set(&d->d_refs, 1);
    list_init(&d->d_child);
    list_init(&d->d_subdirs);
    list_init(&d->d_mounts);
    return d;
}

struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d)
{
    if (d)
        refcount_inc(&d->d_refs);
    return d;
}

/* Whether only the cache holds `d`, and has no reason to. A new user comes from the
 * cache, which takes the lock, or from a reference that there is already. */
static bool vfs_d_unused(struct vfs_dentry *d)
{
    return (d->d_sb->s_flags & VFS_SHARED) && !list_empty(&d->d_child) &&
           refcount_read(&d->d_refs) == 1;
}

/* Freeing a dentry drops its hold on the parent, which may free that too. */
void vfs_dentry_put(struct vfs_dentry *d)
{
    if (!d)
        return;
    vfs_lock();
    while (d) {
        struct vfs_dentry *parent = d->d_parent;

        if (!refcount_dec_and_test(&d->d_refs)) {
            if (!vfs_d_unused(d))
                break;
            list_del_init(&d->d_child);
            continue;           /* with the reference of the cache */
        }
        vfs_inode_put(d->d_inode);
        kfree(d, sizeof(*d));
        d = parent;
    }
    vfs_unlock();
}

/* Take a dentry whose name is gone out of the cache. */
void vfs_d_drop(struct vfs_dentry *d)
{
    if (list_empty(&d->d_child))
        return;
    list_del_init(&d->d_child);
    vfs_dentry_put(d);
}

/* The same with everything below it. Who has one of these dentries open keeps it. */
static void vfs_d_drop_tree(struct vfs_dentry *top)
{
    vfs_dentry_get(top);
    while (!list_empty(&top->d_subdirs)) {
        struct vfs_dentry *d = top;

        while (!list_empty(&d->d_subdirs))
            d = list_entry(d->d_subdirs.next, struct vfs_dentry, d_child);
        vfs_d_drop(d);
    }
    vfs_d_drop(top);
    vfs_dentry_put(top);
}

static struct vfs_dentry *vfs_d_cached(struct vfs_dentry *dir, const char *name)
{
    struct vfs_dentry *d;

    list_for_each_entry(d, &dir->d_subdirs, d_child)
        if (!strcmp(d->d_name, name))
            return d;
    return NULL;
}

/* The child `name` of directory `dir`, from the cache or else the driver.
 * Mounts are not crossed. Returns a new reference in *out. */
int vfs_child(struct vfs_dentry *dir, const char *name,
                     struct vfs_dentry **out)
{
    struct vfs_dentry *d = vfs_d_cached(dir, name);
    struct vfs_inode *in = NULL;
    int rc;

    if (d && d->d_inode->nlink == 0) {
        vfs_d_drop(d);          /* the driver has removed it */
        d = NULL;
    }
    /* What is mounted somewhere stays there, even if the directory goes. */
    if (d && (!(d->d_sb->s_flags & VFS_SHARED) || (d->d_flags & DCACHE_MOUNTED))) {
        *out = vfs_dentry_get(d);
        return 0;
    }

    if (!dir->d_inode->i_ops->lookup)
        return -ENOENT;
    rc = dir->d_inode->i_ops->lookup(dir->d_inode, name, &in);
    if (d && (rc == -ENOENT || (rc == 0 && in != d->d_inode))) {
        vfs_d_drop_tree(d);     /* somebody else has removed or replaced it */
        d = NULL;
    }
    if (rc < 0)
        return rc;
    if (d) {
        vfs_inode_put(in);
        *out = vfs_dentry_get(d);
        return 0;
    }
    d = vfs_dentry_create(in, name, dir);
    vfs_inode_put(in);          /* the dentry holds the inode now */
    if (!d)
        return -ENOMEM;
    list_add_tail(&d->d_child, &dir->d_subdirs);
    *out = vfs_dentry_get(d);   /* the first reference belongs to the cache */
    return 0;
}

/* Follow a rename: `d` is now `name` in `parent`. Moving the dentry rather than
 * dropping it keeps open files and working directories under their new path. */
void vfs_d_move(struct vfs_dentry *d, struct vfs_dentry *parent,
                       const char *name)
{
    struct vfs_dentry *old = d->d_parent;

    list_del(&d->d_child);
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    list_add_tail(&d->d_child, &parent->d_subdirs);
    vfs_dentry_put(old);
}
