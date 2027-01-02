/*
 * memory_file.c - files without a name that are only in memory: shared memory, which the
 * processes have mapped, and pipes.
 */
#include <uapi/errno.h>
#include <uapi/syscall.h>
#include "internal.h"

/* They need a filesystem, which is not mounted anywhere. Under vfs_lock(). */
static int memory_mount(struct vfs_mount **out)
{
    static struct vfs_mount *mount;
    const struct vfs_source source = { .name = "", .data = "" };
    struct vfs_super *sb;
    int rc;

    if (!mount) {
        rc = vfs_super_open(vfs_find_type("ramfs"), &source, &sb);
        if (rc < 0)
            return rc;
        mount = vfs_mount_create(sb, sb->s_root, 0, "memory");
    }
    *out = mount;
    return mount ? 0 : -ENOMEM;
}

int vfs_unnamed(const char *name, u32 mode, struct vfs_path *out)
{
    struct vfs_path path = { 0 };
    struct vfs_inode *in = NULL;
    int rc;

    vfs_lock();
    rc = memory_mount(&path.mnt);
    if (rc == 0) {
        struct vfs_inode *root = path.mnt->mnt_root->d_inode;

        rc = root->i_ops->create_unnamed(root, mode, &in);
    }
    if (rc == 0) {
        path.dentry = vfs_dentry_create(in, name, NULL);
        if (path.dentry)
            *out = vfs_path_get(&path);
        else
            rc = -ENOMEM;
    }
    vfs_dentry_put(path.dentry);        /* *out has its own references */
    vfs_inode_put(in);
    vfs_unlock();
    return rc;
}

int vfs_memory_file(const char *name, u64 size, struct file **out)
{
    struct vfs_path path;
    int rc = vfs_unnamed(name, VFS_IFREG | 0600, &path);

    if (rc < 0)
        return rc;
    rc = vfs_truncate_inode(path.dentry->d_inode, size);
    if (rc == 0)
        rc = vfs_open_path(&path, O_RDWR, out);
    vfs_path_put(&path);
    return rc;
}
