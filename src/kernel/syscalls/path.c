/*
 * path.c - files by name, and their metadata.
 */
#include <types.h>
#include <kstring.h>
#include <ktime.h>
#include <process.h>
#include <vfs.h>
#include <syscall.h>
#include "syscalls.h"

long sc_fstat(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    struct kstat st;
    long rc;

    if (!f)
        return -EBADF;

    if (f->ops && f->ops->stat) {
        rc = f->ops->stat(f, &st);
    } else {
        memset(&st, 0, sizeof(st));
        st.mode = 0020000u | 0666u;
        st.nlink = 1;
        st.blksize = PAGE_SIZE;
        st.ino = f->ino;
        rc = 0;
    }
    if (rc == 0 && copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        rc = -EFAULT;
    file_put(f);
    return rc;
}

/* stat(2) / lstat(2): fill a kstat by resolving a path against the cwd. */
long sc_stat(struct syscall_regs *r)
{
    char path[256];
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    vfs_stat_inode(d->d_inode, &st);
    vfs_dentry_put(d);
    if (copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* lstat(2): like stat, but the final component is not dereferenced when it is
 * a symlink — the caller sees the link's own metadata. */
long sc_lstat(struct syscall_regs *r)
{
    char path[256];
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup_nofollow(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    vfs_stat_inode(d->d_inode, &st);
    vfs_dentry_put(d);
    if (copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* fstatat(2): stat relative to a directory fd (or the cwd for AT_FDCWD). With
 * AT_SYMLINK_NOFOLLOW, a trailing symlink reports its own metadata. */
long sc_fstatat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg3(r);
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    if (path[0] == '\0')
        return -ENOENT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = (flags & AT_SYMLINK_NOFOLLOW)
             ? vfs_path_lookup_nofollow(path, base, &d)
             : vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    vfs_stat_inode(d->d_inode, &st);
    vfs_dentry_put(d);
    if (copy_to_user(arg2(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* access(2): check whether the file exists and the requested access bits.
 * Everything is a single root user, so only existence (F_OK) is meaningful
 * today; a read-only mount refuses W_OK. */
long sc_access(struct syscall_regs *r)
{
    char path[256];
    int mode = (int)(s32)arg1(r);
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    long rc;

    if (mode & ~(R_OK | W_OK | X_OK))
        return -EINVAL;
    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    if (mode & W_OK && d->d_inode->i_sb &&
        (d->d_inode->i_sb->s_flags & VFS_RDONLY))
        rc = -EROFS;
    else
        rc = 0;
    vfs_dentry_put(d);
    return rc;
}

/* chdir(2): resolve a path against the current directory, require a
 * directory, and record it as the task's cwd. */
long sc_chdir(struct syscall_regs *r)
{
    char user[256];
    long rc;

    if (copy_string_from_user(user, arg0(r), sizeof(user)) < 0)
        return -EFAULT;
    rc = vfs_set_cwd(user);
    if (rc < 0)
        return rc;
    return 0;
}

/* fchdir(2): change the working directory to the directory an open fd refers
 * to. */
long sc_fchdir(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    struct file *f;
    struct vfs_dentry *d;
    long rc;

    if (!t)
        return -ESRCH;
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    if (!vfs_file_is_fs(f) || !f->dentry) {
        file_put(f);
        return -EBADF;
    }
    d = vfs_dentry_get(f->dentry);
    file_put(f);
    rc = vfs_set_cwd_dentry(d);
    return rc;
}

long sc_getcwd(struct syscall_regs *r)
{
    size_t size = (size_t)arg1(r);
    char buf[VFS_PATH_MAX];
    int rc;

    rc = vfs_getcwd(buf, sizeof(buf));
    if (rc < 0)
        return rc;
    if (strlen(buf) + 1 > size)
        return -ERANGE;
    return copy_to_user(arg0(r), buf, strlen(buf) + 1) < 0 ? -EFAULT : 0;
}

/* --------------- mutating path operations (VFS inode_ops) --------------- */

long sc_mkdir(struct syscall_regs *r)
{
    char path[256];
    u32 mode = (u32)arg1(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_mkdir(path, mode & 07777);
}

/* mkdirat(2)/unlinkat(2)/renameat(2): the dirfd-relative mutating forms.
 * unlinkat honours AT_REMOVEDIR (rmdir) when set. */
long sc_mkdirat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 mode = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = vfs_mkdir_base(base, path, mode & 07777);
    vfs_dentry_put(base);
    return rc;
}

long sc_rmdir(struct syscall_regs *r)
{
    char path[256];

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_rmdir(path);
}

long sc_unlink(struct syscall_regs *r)
{
    char path[256];

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_unlink(path);
}

long sc_unlinkat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (flags & ~AT_REMOVEDIR)
        return -EINVAL;
    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = (flags & AT_REMOVEDIR) ? vfs_rmdir_base(base, path)
                                : vfs_unlink_base(base, path);
    vfs_dentry_put(base);
    return rc;
}

long sc_rename(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];

    if (copy_string_from_user(oldpath, arg0(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg1(r), sizeof(newpath)) < 0)
        return -EFAULT;
    return vfs_rename(oldpath, newpath);
}

long sc_renameat(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];
    int odirfd = (int)(s32)arg0(r);
    int ndirfd = (int)(s32)arg2(r);
    struct vfs_dentry *obase, *nbase;
    long rc;

    if (copy_string_from_user(oldpath, arg1(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg3(r), sizeof(newpath)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(odirfd, &obase);
    if (rc < 0)
        return rc;
    rc = vfs_dirfd_base(ndirfd, &nbase);
    if (rc < 0) {
        vfs_dentry_put(obase);
        return rc;
    }
    rc = vfs_rename_base(obase, nbase, oldpath, newpath);
    vfs_dentry_put(nbase);
    vfs_dentry_put(obase);
    return rc;
}

long sc_symlink(struct syscall_regs *r)
{
    char target[VFS_PATH_MAX];
    char linkpath[256];

    if (copy_string_from_user(target, arg0(r), sizeof(target)) < 0)
        return -EFAULT;
    if (copy_string_from_user(linkpath, arg1(r), sizeof(linkpath)) < 0)
        return -EFAULT;
    return vfs_symlink(target, linkpath);
}

long sc_link(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];

    if (copy_string_from_user(oldpath, arg0(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg1(r), sizeof(newpath)) < 0)
        return -EFAULT;
    return vfs_link(oldpath, newpath);
}

long sc_readlink(struct syscall_regs *r)
{
    char path[256];
    size_t size = (size_t)arg2(r);
    char buf[VFS_PATH_MAX];
    int rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    if (size > sizeof(buf))
        return -EINVAL;
    rc = vfs_readlink(path, buf, size);
    if (rc < 0)
        return rc;
    /* readlink returns the byte count written into the user buffer: the
     * link contents without a terminator. */
    if (copy_to_user(arg1(r), buf, (size_t)rc) < 0)
        return -EFAULT;
    return rc;
}

static long setattr_path(u64 upath, const struct vfs_attr *attr)
{
    char path[256];

    if (copy_string_from_user(path, upath, sizeof(path)) < 0)
        return -EFAULT;
    return vfs_setattr_path(path, attr);
}

static long setattr_fd(int fd, const struct vfs_attr *attr)
{
    struct file *f = fd_get(caller(), fd);
    long rc = -EINVAL;

    if (!f)
        return -EBADF;
    if (vfs_file_is_fs(f))
        rc = vfs_setattr_inode(vfs_file_inode(f), attr);
    file_put(f);
    return rc;
}

/* An id of -1 stays as it is. */
static struct vfs_attr owner_attr(u32 uid, u32 gid)
{
    return (struct vfs_attr){
        .valid = (uid != (u32)-1 ? VFS_ATTR_UID : 0) |
                 (gid != (u32)-1 ? VFS_ATTR_GID : 0),
        .uid = uid,
        .gid = gid,
    };
}

long sc_chmod(struct syscall_regs *r)
{
    struct vfs_attr attr = { .valid = VFS_ATTR_MODE, .mode = (u32)arg1(r) };

    return setattr_path(arg0(r), &attr);
}

long sc_fchmod(struct syscall_regs *r)
{
    struct vfs_attr attr = { .valid = VFS_ATTR_MODE, .mode = (u32)arg1(r) };

    return setattr_fd((int)(s32)arg0(r), &attr);
}

long sc_chown(struct syscall_regs *r)
{
    struct vfs_attr attr = owner_attr((u32)arg1(r), (u32)arg2(r));

    return setattr_path(arg0(r), &attr);
}

long sc_fchown(struct syscall_regs *r)
{
    struct vfs_attr attr = owner_attr((u32)arg1(r), (u32)arg2(r));

    return setattr_fd((int)(s32)arg0(r), &attr);
}

/* Read the two times of utimensat(2) into `attr`. */
static long times_from_user(u64 utimes, struct vfs_attr *attr)
{
    struct timespec ts[2] = { { 0, UTIME_NOW }, { 0, UTIME_NOW } };
    u64 now = ktime_realtime_ns();
    u64 *to[2] = { &attr->atime, &attr->mtime };
    static const u32 valid[2] = { VFS_ATTR_ATIME, VFS_ATTR_MTIME };

    if (utimes && copy_from_user(ts, utimes, sizeof(ts)) < 0)
        return -EFAULT;
    for (int i = 0; i < 2; i++) {
        if (ts[i].tv_nsec == UTIME_OMIT)
            continue;
        attr->valid |= valid[i];
        if (ts[i].tv_nsec == UTIME_NOW) {
            *to[i] = now;
            continue;
        }
        if (ts[i].tv_nsec < 0 || ts[i].tv_nsec >= (long)NSEC_PER_SEC ||
            ts[i].tv_sec < 0 || ts[i].tv_sec > UTIME_MAX_SEC)
            return -EINVAL;
        *to[i] = (u64)ts[i].tv_sec * NSEC_PER_SEC + (u64)ts[i].tv_nsec;
    }
    return 0;
}

/* utimensat(dirfd, path, times, flags). Without a path it is about the file
 * `dirfd` itself, which is how futimens(3) works. */
long sc_utimensat(struct syscall_regs *r)
{
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg3(r);
    struct vfs_attr attr = { 0 };
    struct vfs_dentry *base, *d = NULL;
    char path[256];
    long rc;

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    rc = times_from_user(arg2(r), &attr);
    if (rc < 0)
        return rc;
    if (!arg1(r))
        return flags ? -EINVAL : setattr_fd(dirfd, &attr);

    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    if (path[0] == '\0')
        return -ENOENT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = flags & AT_SYMLINK_NOFOLLOW ? vfs_path_lookup_nofollow(path, base, &d)
                                     : vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    rc = vfs_setattr_inode(d->d_inode, &attr);
    vfs_dentry_put(d);
    return rc;
}

long sc_truncate(struct syscall_regs *r)
{
    char path[256];
    s64 len = (s64)arg1(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    if (len < 0)
        return -EINVAL;
    return vfs_truncate_path(path, (u64)len);
}

long sc_ftruncate(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    s64 len = (s64)arg1(r);
    struct file *f;
    struct vfs_inode *in;
    long rc;

    if (len < 0)
        return -EINVAL;
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    in = vfs_file_inode(f);
    if (!vfs_file_is_fs(f) || (in->mode & VFS_IFMT) != VFS_IFREG ||
        (f->f_flags & O_ACCMODE) == O_RDONLY)
        rc = -EINVAL;
    else
        rc = vfs_truncate_inode(in, (u64)len);
    file_put(f);
    return rc;
}

long sc_fallocate(struct syscall_regs *r)
{
    u32 mode = (u32)arg1(r);
    s64 off = (s64)arg2(r);
    s64 len = (s64)arg3(r);
    struct file *f;
    long rc;

    if (off < 0 || len <= 0)
        return -EINVAL;
    if (off > INT64_MAX - len)
        return -EFBIG;
    if (mode & ~(FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
        return -EOPNOTSUPP;
    if ((mode & FALLOC_FL_PUNCH_HOLE) &&
        mode != (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE))
        return -EOPNOTSUPP;

    f = fd_get(caller(), (int)(s32)arg0(r));
    if (!f)
        return -EBADF;
    if ((f->f_flags & O_ACCMODE) == O_RDONLY)
        rc = -EBADF;
    else if (!vfs_file_is_fs(f))
        rc = -ESPIPE;
    else
        rc = vfs_fallocate_inode(vfs_file_inode(f), mode, (u64)off, (u64)len);
    file_put(f);
    return rc;
}
