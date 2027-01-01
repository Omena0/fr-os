/*
 * vfs_path.h - a place in the tree of files.
 */
#ifndef VFS_PATH_H
#define VFS_PATH_H

struct vfs_mount;
struct vfs_dentry;

/* A dentry alone is not a place: a filesystem can be mounted more than once, and what
 * is above and what is allowed depends on the mount. Without a dentry it is no path.
 * Who stores one holds a reference to both (vfs_path_get() and vfs_path_put()). */
struct vfs_path {
    struct vfs_mount *mnt;
    struct vfs_dentry *dentry;
};

#endif /* VFS_PATH_H */
