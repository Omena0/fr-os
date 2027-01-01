/*
 * internal.h - what the files of the VFS share. Everything here is called under
 * vfs_lock().
 */
#ifndef VFS_INTERNAL_H
#define VFS_INTERNAL_H

#include <vfs.h>

extern struct list_head vfs_mounts_global;
extern struct vfs_mount *vfs_root;

static inline bool vfs_is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

/* vfs.c */
struct fs_type *vfs_find_type(const char *name);

/* inode.c */
void vfs_accessed(struct vfs_inode *in);
void vfs_refresh(struct vfs_inode *in);
int vfs_may_write(struct vfs_inode *in);

/* dentry.c */
int vfs_child(struct vfs_dentry *dir, const char *name, struct vfs_dentry **out);
void vfs_d_drop(struct vfs_dentry *d);
void vfs_d_move(struct vfs_dentry *d, struct vfs_dentry *parent, const char *name);

/* mount.c */
struct vfs_mount *vfs_mount_at_root(const struct vfs_dentry *d);
struct vfs_dentry *vfs_follow_mount(struct vfs_dentry *d);

/* path.c */
int vfs_walk(const char *path, struct vfs_dentry *base, struct vfs_dentry **out,
             bool follow_final);
struct vfs_dentry *vfs_task_cwd_base(void);

#endif /* VFS_INTERNAL_H */
