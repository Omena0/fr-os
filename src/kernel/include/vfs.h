/*
 * vfs.h — the virtual filesystem layer.
 *
 * One superblock per mounted filesystem, one inode per file-system object, one
 * dentry per named directory entry, one mount per place a filesystem is grafted
 * into the tree. The syscalls (open, stat, mkdir, ...) talk only to the VFS;
 * each filesystem driver fills in the inode and file operation tables.
 *
 * Mount model: a mount shows a filesystem, or a directory of it, at a path in another
 * mount. So places are given as struct vfs_path, a mount and a dentry. Path lookup
 * crosses from a path with something mounted on it to the root of that mount, and ".."
 * at such a root goes back. The same dentry can be seen in several mounts.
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
#include <pagecache.h>
#include <spinlock.h>
#include <textbuf.h>
#include <process.h>
#include <vfs_path.h>
#include <uapi/mount.h>

#define VFS_NAME_MAX    255
#define VFS_PATH_MAX    4096
#define VFS_SYMLINK_MAX 40

/* File-type bits (kept in the low bits of the mode). */
#define VFS_IFMT  0170000
#define VFS_IFIFO 0010000
#define VFS_IFCHR 0020000
#define VFS_IFDIR 0040000
#define VFS_IFBLK 0060000
#define VFS_IFREG 0100000
#define VFS_IFLNK 0120000
#define VFS_IFSOCK 0140000

/* And above the permissions. */
#define VFS_SET_UID 04000u
#define VFS_SET_GID 02000u
#define VFS_STICKY  01000u              /* only owners remove what is in the directory */

/* Flags of a mounted filesystem. */
#define VFS_RDONLY 0x0001u               /* the same as MS_RDONLY */
/* Somebody else changes it too. So every name is looked up by the driver, each time, and
 * an inode is dropped with its last user. */
#define VFS_SHARED 0x0002u
/* The driver adds names by itself. So it is asked again for a name that did not exist. */
#define VFS_VOLATILE 0x0004u
/* Its readdir leaves out "." and "..", which the VFS then adds. */
#define VFS_NO_DOTS 0x0008u

struct vfs_inode;
struct vfs_dentry;
struct vfs_super;
struct block_device;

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
    /* Optional: a file without a name, in the filesystem of `dir`. It is a regular one
     * unless `mode` has another type. */
    int (*create_unnamed)(struct vfs_inode *dir, u32 mode, struct vfs_inode **out);
    int (*mkdir)(struct vfs_inode *dir, const char *name, u32 mode);
    /* Optional: a pipe, a socket or a device. The VFS opens those, and a driver only has
     * to remember the mode and rdev of them. */
    int (*mknod)(struct vfs_inode *dir, const char *name, u32 mode, u32 rdev);
    int (*rmdir)(struct vfs_inode *dir, const char *name);
    int (*unlink)(struct vfs_inode *dir, const char *name);
    int (*rename)(struct vfs_inode *odir, const char *oname,
                  struct vfs_inode *ndir, const char *nname);
    int (*symlink)(struct vfs_inode *dir, const char *name,
                   const char *target);
    int (*link)(struct vfs_inode *dir, const char *name,
                struct vfs_inode *target);
    ssize_t (*readlink)(struct vfs_inode *in, char *buf, size_t cap);
    /* Optional: where a link leads, with a reference, if its text is not what counts.
     * -EOPNOTSUPP means that it is. */
    int (*follow)(struct vfs_inode *in, struct vfs_path *out);
    ssize_t (*read)(struct vfs_inode *in, u64 off, void *buf, size_t len);
    ssize_t (*write)(struct vfs_inode *in, u64 off, const void *buf,
                     size_t len);
    /* For the page cache: get the contents of 1 to PAGECACHE_RUN pages that follow each
     * other from the storage, or write them there. What has no storage is zero, and is not
     * written. A filesystem that has these has no other copy of file data. */
    int (*read_pages)(struct vfs_inode *in, struct cached_page **pages, u32 count);
    int (*write_pages)(struct vfs_inode *in, struct cached_page **pages, u32 count);
    /* A process gets this page of a MAP_SHARED mapping, which is not behind the end of the
     * file, for writing. Reserve storage, mark the page dirty before that is on the disk,
     * and set the times. NULL if there are no such mappings. */
    int (*make_writable)(struct vfs_inode *in, struct cached_page *page);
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
    struct pipe *i_pipe;       /* of a VFS_IFIFO that is open: pipe.h */
    struct vfs_super *i_sb;
    const struct inode_ops *i_ops;
    const struct file_ops *i_fops;
    void *i_private;           /* driver-private data */
    struct page_cache pages;
    refcount_t i_refs;
    struct list_head i_sb_list;   /* on the superblock's inode list */
    struct list_head i_hash;      /* see vfs_inode_hash() */
    u64 i_key;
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
#define VFS_ATTR_NOW   0x20u    /* both times are the current one, for vfs_setattr() */

struct vfs_dentry {
    char d_name[VFS_NAME_MAX + 1];
    struct vfs_dentry *d_parent;  /* referenced; NULL for a mount root */
    struct vfs_inode *d_inode;
    struct vfs_super *d_sb;
    struct list_head d_child;     /* sibling link in parent->d_subdirs */
    struct list_head d_subdirs;   /* children of this directory */
    struct list_head d_mounts;    /* what is mounted on it, in any mount */
    struct list_head d_hash;      /* in the cache, by parent and name */
    struct list_head d_lru;       /* while nobody uses it */
    u32 d_flags;
    refcount_t d_refs;
};
#define DCACHE_MOUNTED 0x0001u    /* d_mounts is not empty */

struct vfs_mount {
    struct vfs_super *mnt_sb;
    struct vfs_dentry *mnt_root;    /* what it shows: a directory of mnt_sb */
    struct vfs_path mnt_on;         /* where; none for the root and after MNT_DETACH */
    struct list_head mnt_child;     /* on the d_mounts of mnt_on.dentry */
    struct list_head mnt_list;      /* of all mounts, each after the one it is on */
    struct vfs_mount *mnt_copy;     /* while a tree of mounts is copied */
    u32 mnt_refs;       /* paths in it, mounts on it, and 1 while it is in the tree */
    u32 mnt_writers;    /* files that are open for writing */
    u32 mnt_flags;      /* MS_* that say how it can be used */
    u32 mnt_id;
    char *mnt_source;   /* what mount(2) was given, for people to read */
};

/* Optional operations of a mounted filesystem, called under vfs_lock(). */
struct super_ops {
    /* Write what has changed. This is called every few seconds. */
    int (*writeback)(struct vfs_super *sb);
    /* The machine is about to be turned off: write everything, and leave nothing to
     * recover or check. The filesystem is read-only afterwards. */
    int (*stop)(struct vfs_super *sb);
    /* Change between reading and writing. Without this, only the flag changes. */
    int (*remount)(struct vfs_super *sb, bool read_only);
    /* Fill in what is known of f_blocks to f_ffree, which are 0. */
    int (*statfs)(struct vfs_super *sb, struct statfs *out);
    /* Free `sb` and everything behind it. Nobody uses it or its inodes any more, and
     * stop() was called. */
    void (*release)(struct vfs_super *sb);
};

struct vfs_super {
    struct fs_type *s_type;             /* the VFS sets this one */
    u32 s_magic;
    u32 s_flags;          /* VFS_RDONLY and the like */
    u32 s_blocksize;
    struct vfs_inode *s_root_inode;     /* referenced, as is s_root */
    struct vfs_dentry *s_root;          /* set by the VFS */
    struct list_head s_inodes;
    struct list_head s_dirty;           /* inodes with dirty pages */
    struct list_head s_list;            /* of all superblocks */
    struct block_device *s_dev;         /* or NULL */
    u32 s_dev_id;                       /* for st_dev */
    u32 s_mounts;                       /* goes with the last one */
    u32 s_writers;                      /* the sum of mnt_writers */
    void *s_private;      /* driver-private superblock state */
    const char *s_name;
    const struct super_ops *s_ops;      /* NULL without any */
};

/* What a filesystem is made from. */
struct vfs_source {
    const char *name;           /* never NULL. What it means is up to the driver */
    struct block_device *dev;   /* with VFS_ON_DEVICE */
    bool read_only;             /* do not write to the device */
    const char *data;           /* options, separated by commas; never NULL */
};

/* A kind of filesystem. */
struct fs_type {
    struct module *owner;       /* THIS_MODULE, which stays while one is mounted */
    const char *name;
    u32 flags;
    /* Open it: a new superblock in *out, with s_root_inode. Returns -EINVAL, without a
     * message, if the device has something else on it. A driver that has one tree for
     * everybody returns the same superblock each time, and holds on to it by counting
     * itself in s_mounts. */
    int (*mount)(const struct vfs_source *source, struct vfs_super **out);
    struct list_head list;
};
#define VFS_ON_DEVICE 0x0001u   /* needs a block device */

/* Set up the caches, before a filesystem is registered. */
void vfs_init(void);

/* ------------------------------------------------------------ VFS API ----- */

int vfs_register_type(struct fs_type *fs);
/* When it is not mounted any more, which the module that it is in does not have to check. */
void vfs_unregister_type(struct fs_type *fs);

/* mount(2) and umount2(2), for the kernel too. `source` can be "". */
int vfs_mount(const char *source, const char *target, const char *fstype, u32 flags,
              const char *data);
int vfs_umount(const char *target, u32 flags);
int vfs_statfs(const struct vfs_path *path, struct statfs *out);
/* The text of /proc/mounts and /proc/filesystems. Under vfs_lock(). */
void vfs_show_mounts(struct textbuf *out);
void vfs_show_types(struct textbuf *out);

int vfs_mount_root(void);   /* a disk at /, RAM fs at /tmp, devices at /dev */
void vfs_mount_shares(void);    /* what 9P servers offer, each at / and its tag */
bool vfs_mounted(void);

/* Nests on the owning CPU. Not for interrupt handlers. */
void vfs_lock(void);
void vfs_unlock(void);

/*
 * Paths. `base` is where a relative path begins; NULL, or one without a dentry, is the
 * working directory of the task. What these return in *out is referenced.
 */
int vfs_lookup(const struct vfs_path *base, const char *path, bool follow,
               struct vfs_path *out);   /* follow: a link as the last component too */
/* The base for a system call with a directory descriptor, which can be AT_FDCWD. */
int vfs_dirfd_path(int dirfd, struct vfs_path *out);
int vfs_d_path(const struct vfs_path *path, char *buf, size_t size);
struct vfs_path vfs_path_get(const struct vfs_path *path);
void vfs_path_put(struct vfs_path *path);       /* and clear it */

int vfs_set_cwd(const struct vfs_path *path);
int vfs_getcwd(char *buf, size_t size);

/* -EROFS if the filesystem or the mount is read-only. */
int vfs_may_write(const struct vfs_path *path);

/* Whether the current process may do this, a sum of R_OK, W_OK and X_OK. Returns 0 or
 * -EACCES. The second one is about its real user. */
int vfs_permission(const struct vfs_inode *in, u32 want);
int vfs_permission_real(const struct vfs_inode *in, u32 want);
/* Whether execve(2) gives the program the rights of its owner or group. */
bool vfs_has_privileges(const struct vfs_inode *in);

/* For a driver that makes a superblock: set up what the VFS has in it. */
void vfs_super_init(struct vfs_super *sb);

struct vfs_inode *vfs_inode_create(struct vfs_super *sb);
/* For a driver that has made an inode in `dir`: set its mode, and whom it belongs to. */
void vfs_inode_init_owner(struct vfs_inode *in, const struct vfs_inode *dir, u32 mode);
struct vfs_inode *vfs_inode_get(struct vfs_inode *in);
void vfs_inode_put(struct vfs_inode *in);

/* For drivers: find an inode that is in memory by a number that is the driver's choice.
 * vfs_inode_find() returns a new reference, or NULL. The last vfs_inode_put() takes the
 * inode out again. All under vfs_lock(). */
void vfs_inode_hash(struct vfs_inode *in, u64 key);
void vfs_inode_unhash(struct vfs_inode *in);
struct vfs_inode *vfs_inode_find(struct vfs_super *sb, u64 key);

struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d);
void vfs_dentry_put(struct vfs_dentry *d);

int vfs_open_path(const struct vfs_path *path, u32 flags, struct file **out);
/* A new file without a name that is only in memory. `name` is for people, and `mode` has
 * the type. */
int vfs_unnamed(const char *name, u32 mode, struct vfs_path *out);
/* A regular one, which is open. */
int vfs_memory_file(const char *name, u64 size, struct file **out);
bool vfs_file_is_fs(const struct file *f);
struct vfs_inode *vfs_file_inode(const struct file *f);

/* Shared file-level ops: dispatch through the inode's i_ops. Every driver
 * points its inodes' i_fops at this table. */
extern const struct file_ops vfs_file_ops;
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent);

/* Changes to names. */
int vfs_create(const struct vfs_path *base, const char *path, u32 mode,
               struct vfs_path *out);
int vfs_mkdir(const struct vfs_path *base, const char *path, u32 mode);
/* A pipe, a socket or a device. `mode` has the type. */
int vfs_mknod(const struct vfs_path *base, const char *path, u32 mode, u32 rdev);
int vfs_symlink(const char *target, const struct vfs_path *base, const char *path);
int vfs_link(const struct vfs_path *obase, const char *oldpath,
             const struct vfs_path *nbase, const char *newpath);
int vfs_unlink(const struct vfs_path *base, const char *path);
int vfs_rmdir(const struct vfs_path *base, const char *path);
int vfs_rename(const struct vfs_path *obase, const char *oldpath,
               const struct vfs_path *nbase, const char *newpath);
int vfs_readlink(const struct vfs_path *path, char *buf, size_t size);

/* Files. The caller has made sure that writing is allowed, except for those with a path. */
int vfs_fsync_inode(struct vfs_inode *in);
void vfs_sync(void);
void vfs_stop(void);            /* before the machine is turned off */
void vfs_start_writeback(void);  /* once there are tasks */
int vfs_truncate_inode(struct vfs_inode *in, u64 size);
int vfs_fallocate_inode(struct vfs_inode *in, u32 mode, u64 off, u64 len);
int vfs_setattr(const struct vfs_path *path, const struct vfs_attr *attr);
void vfs_stat_inode(struct vfs_inode *in, struct kstat *st);
u64 vfs_inode_size(struct vfs_inode *in);       /* what it is now */

/*
 * Set the times to now, in memory. A driver calls these before it stores an inode:
 * vfs_touch() when the contents have changed, or the names in a directory, and
 * vfs_touch_ctime() when only the inode itself has, such as its link count. The VFS
 * takes care of reads and of vfs_setattr().
 */
void vfs_touch(struct vfs_inode *in);
void vfs_touch_ctime(struct vfs_inode *in);
int vfs_read_all(struct vfs_inode *in, void **buf, size_t *size);

#endif /* VFS_H */
