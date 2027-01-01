/*
 * vfs.h — the virtual filesystem layer.
 *
 * One superblock per mounted filesystem, one inode per file-system object, one
 * dentry per named directory entry, one mount per place a filesystem is grafted
 * into the tree. The syscalls (open, stat, mkdir, ...) talk only to the VFS;
 * each filesystem driver fills in the inode and file operation tables.
 *
 * Mount model: a mountpoint dentry (DCACHE_MOUNTED) owns a list of mounts whose
 * mnt_mountpoint is that dentry. Path lookup crosses downward from the
 * mountpoint to the mount's root on entry, and ".." at a mount root jumps back
 * to the mountpoint and continues upward there. A mount root has no parent
 * dentry, so each driver's tree stays self-contained.
 *
 * The dentry tree is the cache: names resolved by inode_ops.lookup are hung
 * under the parent dentry's d_subdirs and reused. Symlinks are followed during
 * lookup up to VFS_SYMLINK_MAX hops.
 *
 * Locking: vfs_lock() covers the dentry tree, the inode lists and every driver
 * operation. The functions below take it themselves; it nests.
 */
#ifndef VFS_H
#define VFS_H

#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <process.h>

#define VFS_NAME_MAX    255
#define VFS_PATH_MAX    4096
#define VFS_SYMLINK_MAX 40

/* File-type bits (kept in the low bits of the mode). */
#define VFS_IFMT  0170000
#define VFS_IFCHR 0020000
#define VFS_IFDIR 0040000
#define VFS_IFREG 0100000
#define VFS_IFLNK 0120000

/* Flags of a mounted filesystem. */
#define VFS_RDONLY 0x0001u
/* Somebody else changes it too. So every name is looked up by the driver, each time, and
 * an inode is dropped with its last user. */
#define VFS_SHARED 0x0002u

struct vfs_inode;
struct vfs_dentry;
struct vfs_mount;
struct vfs_super;

/*
 * Inode operations, always called under vfs_lock().
 *
 * lookup and create return a referenced inode (i_sb set); the VFS installs it
 * into the dcache. Names are single components, never empty, "." or "..".
 *
 * The VFS checks these before calling, so a driver need not:
 *   - unlink gets a name that exists and is not a directory, rmdir one that is;
 *   - link gets a target on the same superblock that is not a directory;
 *   - rename gets two directories on the same superblock, a source that exists,
 *     and a target that is either absent or a different inode of the same kind
 *     (directory or not). It must replace such a target.
 * Whether a directory is empty is the driver's to check (-ENOTEMPTY).
 *
 * A driver keeps nlink current: unlinking the last name sets it to 0, and iput,
 * called when the last reference goes, then frees the storage. A driver may also
 * remove a name by itself; the VFS then forgets a cached dentry with nlink 0.
 */
struct inode_ops {
    /* Optional: open(2) gives this file, which has nothing more to do with the
     * inode, and not one that reads and writes the inode itself. */
    int (*open)(struct vfs_inode *in, u32 flags, struct file **out);
    /* Optional: open(2) is about to make a file of this inode, for the access that
     * `flags` has. An error fails it. */
    int (*prepare)(struct vfs_inode *in, u32 flags);
    /* Optional, for VFS_SHARED: read the attributes again. If that fails, they stay. */
    void (*refresh)(struct vfs_inode *in);
    int (*lookup)(struct vfs_inode *dir, const char *name,
                  struct vfs_inode **out);
    int (*create)(struct vfs_inode *dir, const char *name, u32 mode,
                  struct vfs_inode **out);
    int (*mkdir)(struct vfs_inode *dir, const char *name, u32 mode);
    int (*rmdir)(struct vfs_inode *dir, const char *name);
    int (*unlink)(struct vfs_inode *dir, const char *name);
    int (*rename)(struct vfs_inode *odir, const char *oname,
                  struct vfs_inode *ndir, const char *nname);
    int (*symlink)(struct vfs_inode *dir, const char *name,
                   const char *target);
    int (*link)(struct vfs_inode *dir, const char *name,
                struct vfs_inode *target);
    ssize_t (*readlink)(struct vfs_inode *in, char *buf, size_t cap);
    ssize_t (*read)(struct vfs_inode *in, u64 off, void *buf, size_t len);
    ssize_t (*write)(struct vfs_inode *in, u64 off, const void *buf,
                     size_t len);
    int (*truncate)(struct vfs_inode *in, u64 size);
    /* Reserve, zero or give back storage of a regular file. `mode` is one of the
     * combinations of FALLOC_FL_* that fallocate(2) allows. */
    int (*fallocate)(struct vfs_inode *in, u32 mode, u64 off, u64 len);
    /* Store the inode: the VFS has changed what `changed` (VFS_ATTR_*) says, and the
     * ctime. NULL means there is no storage behind it. */
    int (*store)(struct vfs_inode *in, u32 changed);
    int (*readdir)(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                   size_t cap);
    int (*fsync)(struct vfs_inode *in);   /* make past writes durable */
    void (*iput)(struct vfs_inode *in);   /* free driver-private state */
};

/* Becomes the page cache later; empty for now. */
struct vfs_inode {
    u32 ino;
    u32 mode;          /* type bits | permission bits */
    u32 nlink;
    u32 uid;
    u32 gid;
    u64 size;
    u64 blocks;
    u64 atime, mtime, ctime;   /* ns since 1970; see vfs_touch() */
    u32 rdev;                  /* device number, of a device */
    struct vfs_super *i_sb;
    const struct inode_ops *i_ops;
    const struct file_ops *i_fops;
    void *i_private;           /* driver-private data */
    refcount_t i_refs;
    struct list_head i_sb_list;   /* on the superblock's inode list */
};

/* Changes to an inode's metadata. `valid` says which fields count. */
struct vfs_attr {
    u32 valid;
    u32 mode;          /* permission bits */
    u32 uid;
    u32 gid;
    u64 atime;
    u64 mtime;
};
#define VFS_ATTR_MODE  0x01u
#define VFS_ATTR_UID   0x02u
#define VFS_ATTR_GID   0x04u
#define VFS_ATTR_ATIME 0x08u
#define VFS_ATTR_MTIME 0x10u

struct vfs_dentry {
    char d_name[VFS_NAME_MAX + 1];
    struct vfs_dentry *d_parent;  /* referenced; NULL for a mount root */
    struct vfs_inode *d_inode;
    struct vfs_super *d_sb;
    struct list_head d_child;     /* sibling link in parent->d_subdirs */
    struct list_head d_subdirs;   /* children of this directory */
    struct list_head d_mounts;    /* mounts grafted onto this dentry */
    u32 d_flags;
    refcount_t d_refs;
};
#define DCACHE_MOUNTED 0x0001u

struct vfs_mount {
    struct vfs_super *mnt_sb;
    struct vfs_dentry *mnt_root;       /* root dentry of the mounted tree */
    struct vfs_dentry *mnt_mountpoint; /* dentry in the parent fs */
    struct list_head mnt_child;        /* on the mountpoint's d_mounts */
    u32 mnt_flags;
    char mnt_devname[64];
    struct list_head mnt_global;       /* on the global mount list */
};

/* Optional operations of a mounted filesystem, called under vfs_lock(). */
struct super_ops {
    /* Write what has changed. This is called every few seconds. */
    int (*writeback)(struct vfs_super *sb);
    /* The machine is about to be turned off: write everything, and leave nothing to
     * recover or check. The filesystem is read-only afterwards. */
    int (*stop)(struct vfs_super *sb);
};

struct vfs_super {
    u32 s_magic;
    u32 s_flags;          /* VFS_RDONLY, VFS_SHARED */
    u32 s_blocksize;
    struct vfs_inode *s_root_inode;
    struct list_head s_inodes;
    void *s_private;      /* driver-private superblock state */
    const char *s_name;
    const struct super_ops *s_ops;      /* NULL without any */
};

/* Driver registration. */
struct fs_type {
    const char *name;
    /* Build a superblock for `devname` ("" for the first device that has this
     * filesystem, or for RAM drivers) and hang its root dentry off *mount. Returns 0
     * or -errno, which is -ENODEV if there is no such device. */
    int (*mount)(struct fs_type *fs, const char *devname,
                 struct vfs_mount **mount);
    struct list_head list;
};

/* Called early in main(); registers a filesystem driver. */
void vfs_init_ext4(void);
void vfs_init_frfs(void);
void vfs_init_ramfs(void);
void vfs_init_9p(void);

/* ------------------------------------------------------------ VFS API ----- */

struct vfs_mount *vfs_root_mount(void);

int vfs_register_type(struct fs_type *fs);
int vfs_mount(const char *fstype, const char *devname, const char *target,
              u32 flags);
int vfs_mount_root(void);   /* a disk at /, RAM fs at /tmp, devices at /dev */
void vfs_mount_shares(void);    /* what 9P servers offer, each at / and its tag */
bool vfs_mounted(void);

/* Nests on the owning CPU. Not for interrupt handlers. */
void vfs_lock(void);
void vfs_unlock(void);

/* Walk `path` from the task cwd (or `base`, which is ref'd by the caller).
 * Returns a new-referenced dentry or an errno. */
int vfs_path_lookup(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out);
int vfs_path_lookup_nofollow(const char *path, struct vfs_dentry *base,
                             struct vfs_dentry **out);
int vfs_dirfd_base(int dirfd, struct vfs_dentry **base);
int vfs_d_path(const struct vfs_dentry *d, char *buf, size_t size);

struct vfs_dentry *vfs_cwd(void);
int vfs_set_cwd(const char *path);
int vfs_set_cwd_dentry(struct vfs_dentry *d);   /* takes a reference */
int vfs_getcwd(char *buf, size_t size);

struct vfs_inode *vfs_inode_create(struct vfs_super *sb);
struct vfs_inode *vfs_inode_get(struct vfs_inode *in);
void vfs_inode_put(struct vfs_inode *in);
struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d);
void vfs_dentry_put(struct vfs_dentry *d);

int vfs_open_dentry(struct vfs_dentry *d, u32 flags, struct file **out);
bool vfs_file_is_fs(const struct file *f);
struct vfs_inode *vfs_file_inode(const struct file *f);
int vfs_file_release(struct file *f);

/* Shared file-level ops: dispatch through the inode's i_ops. Every driver
 * points its inodes' i_fops at this table. */
extern const struct file_ops vfs_file_ops;
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent);

int vfs_mkdir(const char *path, u32 mode);
int vfs_mkdir_base(struct vfs_dentry *base, const char *path, u32 mode);
int vfs_unlink(const char *path);
int vfs_unlink_base(struct vfs_dentry *base, const char *path);
int vfs_rmdir(const char *path);
int vfs_rmdir_base(struct vfs_dentry *base, const char *path);
int vfs_rename(const char *oldpath, const char *newpath);
int vfs_rename_base(struct vfs_dentry *obase, struct vfs_dentry *nbase,
                    const char *oldpath, const char *newpath);
int vfs_symlink(const char *target, const char *linkpath);
int vfs_link(const char *oldpath, const char *newpath);
int vfs_readlink(const char *path, char *buf, size_t size);
int vfs_fsync_inode(struct vfs_inode *in);
void vfs_sync(void);
void vfs_stop(void);            /* before the machine is turned off */
void vfs_start_writeback(void);  /* once there are tasks */
int vfs_truncate_inode(struct vfs_inode *in, u64 size);
int vfs_fallocate_inode(struct vfs_inode *in, u32 mode, u64 off, u64 len);
int vfs_truncate_path(const char *path, u64 size);
int vfs_setattr_inode(struct vfs_inode *in, const struct vfs_attr *attr);
int vfs_setattr_path(const char *path, const struct vfs_attr *attr);
void vfs_stat_inode(struct vfs_inode *in, struct kstat *st);
u64 vfs_inode_size(struct vfs_inode *in);       /* what it is now */

/*
 * Set the times to now, in memory. A driver calls these before it stores an inode:
 * vfs_touch() when the contents have changed, or the names in a directory, and
 * vfs_touch_ctime() when only the inode itself has, such as its link count. The VFS
 * takes care of reads and of vfs_setattr_inode().
 */
void vfs_touch(struct vfs_inode *in);
void vfs_touch_ctime(struct vfs_inode *in);
int vfs_read_all_path(const char *path, void **buf, size_t *size);
/* Returns the new file in *out, with a reference. */
int vfs_creat_base(struct vfs_dentry *base, const char *path, u32 mode,
                   struct vfs_dentry **out);

#endif /* VFS_H */
