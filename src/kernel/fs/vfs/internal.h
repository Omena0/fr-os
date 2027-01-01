/*
 * internal.h - what the files of the VFS share. Everything here is called under
 * vfs_lock().
 */
#ifndef VFS_INTERNAL_H
#define VFS_INTERNAL_H

#include <vfs.h>

extern struct list_head vfs_mounts;      /* each after the one it is on */
extern struct list_head vfs_supers;
extern struct vfs_mount *vfs_root;

static inline bool vfs_is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

/* vfs.c */
struct fs_type *vfs_find_type(const char *name);

/* inode.c */
void vfs_accessed(const struct vfs_path *path);
void vfs_refresh(struct vfs_inode *in);

/* dentry.c */
int vfs_child(struct vfs_dentry *dir, const char *name, struct vfs_dentry **out);
void vfs_d_drop(struct vfs_dentry *d);
void vfs_d_drop_tree(struct vfs_dentry *top);
void vfs_d_move(struct vfs_dentry *d, struct vfs_dentry *parent, const char *name);

/* mount.c */
int vfs_super_open(struct fs_type *fs, const struct vfs_source *source,
                   struct vfs_super **out);
struct vfs_mount *vfs_mount_create(struct vfs_super *sb, struct vfs_dentry *root,
                                   u32 flags, const char *source);
/* If something is mounted at `path`, go on to its root. */
void vfs_follow_mounts(struct vfs_path *path);

/* path.c: what vfs_lookup() does. */
int vfs_walk(const struct vfs_path *base, const char *path, bool follow_final,
             struct vfs_path *out);

#endif /* VFS_INTERNAL_H */
