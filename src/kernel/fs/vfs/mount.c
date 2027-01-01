/*
 * mount.c - what is mounted where.
 */
#include <kstring.h>
#include <uapi/errno.h>
#include "internal.h"

struct list_head vfs_mounts_global = LIST_HEAD_INIT(vfs_mounts_global);

/* The mount rooted at dentry `d` (d is a mount root), or NULL. */
struct vfs_mount *vfs_mount_at_root(const struct vfs_dentry *d)
{
    struct vfs_mount *m;

    list_for_each_entry(m, &vfs_mounts_global, mnt_global)
        if (m->mnt_root == d)
            return m;
    return NULL;
}

/* The mount grafted onto mountpoint `d`, or NULL. */
static struct vfs_mount *vfs_mount_at_point(const struct vfs_dentry *d)
{
    struct vfs_mount *m;

    list_for_each_entry(m, &d->d_mounts, mnt_child)
        return m;
    return NULL;
}

/* Cross from a mountpoint to the root mounted on it. Consumes the reference on
 * `d` and returns one on the result. */
struct vfs_dentry *vfs_follow_mount(struct vfs_dentry *d)
{
    while (d->d_flags & DCACHE_MOUNTED) {
        struct vfs_mount *m = vfs_mount_at_point(d);
        struct vfs_dentry *root;

        if (!m || !m->mnt_root)
            break;
        root = vfs_dentry_get(m->mnt_root);
        vfs_dentry_put(d);
        d = root;
    }
    return d;
}

static int vfs_mount_locked(const char *fstype, const char *devname,
                            const char *target, u32 flags)
{
    struct fs_type *fs = vfs_find_type(fstype);
    struct vfs_dentry *mp = NULL;
    struct vfs_mount *mnt = NULL;
    int rc;

    if (!fs)
        return -ENODEV;
    rc = vfs_path_lookup(target, NULL, &mp);
    if (rc < 0)
        return rc;
    if (!vfs_is_dir(mp->d_inode)) {
        vfs_dentry_put(mp);
        return -ENOTDIR;
    }
    /* Cannot mount over an existing mount (no stacking yet). The lookup has
     * crossed it already, so what it returned is that mount's root. */
    if (vfs_mount_at_root(mp)) {
        vfs_dentry_put(mp);
        return -EBUSY;
    }

    rc = fs->mount(fs, devname, &mnt);
    if (rc < 0) {
        vfs_dentry_put(mp);
        return rc;
    }
    mnt->mnt_mountpoint = mp;          /* steal the reference */
    mnt->mnt_flags = flags;
    mnt->mnt_sb->s_flags |= flags & VFS_RDONLY;
    if (devname)
        strlcpy(mnt->mnt_devname, devname, sizeof(mnt->mnt_devname));
    list_add_tail(&mnt->mnt_child, &mp->d_mounts);
    list_add_tail(&mnt->mnt_global, &vfs_mounts_global);
    mp->d_flags |= DCACHE_MOUNTED;
    return 0;
}

int vfs_mount(const char *fstype, const char *devname, const char *target,
              u32 flags)
{
    int rc;

    vfs_lock();
    rc = vfs_mount_locked(fstype, devname, target, flags);
    vfs_unlock();
    return rc;
}
