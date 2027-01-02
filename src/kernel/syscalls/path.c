/*
 * path.c - files by name, and their metadata.
 */
#include <fs_context.h>
#include <types.h>
#include <cred.h>
#include <kstring.h>
#include <ktime.h>
#include <process.h>
#include <signals.h>
#include <vfs.h>
#include <syscall.h>
#include "syscalls.h"

/* ---------------------------------------------------------- path arguments -- */

long path_from_user(u64 user, char **out)
{
    char *path = kmalloc(VFS_PATH_MAX);
    long rc;

    if (!path)
        return -ENOMEM;
    rc = copy_string_from_user(path, user, VFS_PATH_MAX);
    if (rc < 0) {
        kfree(path, VFS_PATH_MAX);
        return rc;
    }
    *out = path;
    return 0;
}

void path_free(char *path)
{
    kfree(path, VFS_PATH_MAX);
}

/* A path and the directory it is relative to. The calls without a descriptor are the
 * ones that have one, with AT_FDCWD. */
struct at {
    struct vfs_path base;
    char *path;
};

static long at_get(struct at *at, int dirfd, u64 user)
{
    long rc = path_from_user(user, &at->path);

    if (rc < 0)
        return rc;
    /* An absolute path does not use the descriptor, which can be anything. */
    rc = vfs_dirfd_path(at->path[0] == '/' ? AT_FDCWD : dirfd, &at->base);
    if (rc < 0)
        path_free(at->path);
    return rc;
}

static void at_put(struct at *at)
{
    vfs_path_put(&at->base);
    path_free(at->path);
}

static long lookup_at(int dirfd, u64 user, bool follow, struct vfs_path *out)
{
    struct at at;
    long rc = at_get(&at, dirfd, user);

    if (rc < 0)
        return rc;
    rc = vfs_lookup(&at.base, at.path, follow, out);
    at_put(&at);
    return rc;
}

/* The permissions of a new file, without those that the process never gives. */
static u32 new_mode(u32 mode)
{
    return mode & 07777 & ~__atomic_load_n(&caller()->fs->umask, __ATOMIC_RELAXED);
}

/* ----------------------------------------------------------------- opening -- */

/* Whether a file of this mode can be opened like this. Who has just created it can do so
 * with any permissions. */
static long check_open(const struct vfs_path *path, u32 flags, bool created)
{
    u32 type = path->dentry->d_inode->mode & VFS_IFMT;
    bool write = (flags & O_ACCMODE) != O_RDONLY;

    if ((flags & O_DIRECTORY) && type != VFS_IFDIR)
        return -ENOTDIR;
    if (type == VFS_IFDIR && (write || (flags & (O_CREAT | O_TRUNC))))
        return -EISDIR;
    if (!created) {
        u32 want = ((flags & O_ACCMODE) != O_WRONLY ? R_OK : 0) |
                   (write || (flags & O_TRUNC) ? W_OK : 0);
        long rc = vfs_permission(path->dentry->d_inode, want);

        if (rc < 0)
            return rc;
    }
    /* Say so here, and not at the first write. A device is not on the filesystem. */
    if ((write || (flags & O_TRUNC)) && type == VFS_IFREG)
        return vfs_may_write(path);
    return 0;
}

static long open_at(int dirfd, u64 user, u32 flags, u32 mode)
{
    const u32 supported = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC |
                          O_APPEND | O_NONBLOCK | O_DIRECTORY | O_CLOEXEC |
                          O_NOCTTY;
    /* These say how to open it, and are no state of the open file. O_NOCTTY is for a
     * terminal, which takes it out itself. */
    const u32 only_open = O_CLOEXEC | O_DIRECTORY | O_CREAT | O_EXCL | O_TRUNC;
    struct vfs_path path;
    struct vfs_inode *in;
    struct file *f;
    struct at at;
    bool created = false;
    long rc;

    if (flags & ~supported || (flags & O_ACCMODE) == O_ACCMODE)
        return -EINVAL;
    rc = at_get(&at, dirfd, user);
    if (rc < 0)
        return rc;
    rc = vfs_lookup(&at.base, at.path, true, &path);
    if (rc == 0 && (flags & O_EXCL) && (flags & O_CREAT)) {
        vfs_path_put(&path);
        rc = -EEXIST;
    } else if (rc == -ENOENT && (flags & O_CREAT)) {
        rc = vfs_create(&at.base, at.path, new_mode(mode) | VFS_IFREG, &path);
        created = rc == 0;
    }
    at_put(&at);
    if (rc < 0)
        return rc;

    in = path.dentry->d_inode;
    rc = check_open(&path, flags, created);
    /* There is nothing to cut off in a device. */
    if (rc == 0 && (flags & O_TRUNC) && (in->mode & VFS_IFMT) == VFS_IFREG)
        rc = vfs_truncate_inode(in, 0);
    if (rc == 0)
        rc = vfs_open_path(&path, flags & ~only_open, &f);
    vfs_path_put(&path);
    if (rc < 0)
        return rc;
    rc = fd_install(caller(), f, flags & O_CLOEXEC ? FD_CLOEXEC : 0);
    if (rc < 0)
        file_put(f);
    return rc;
}

long sc_open(struct syscall_regs *r)
{
    return open_at(AT_FDCWD, arg0(r), (u32)arg1(r), (u32)arg2(r));
}

long sc_openat(struct syscall_regs *r)
{
    return open_at((int)(s32)arg0(r), arg1(r), (u32)arg2(r), (u32)arg3(r));
}

/* ------------------------------------------------------------- information -- */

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

static long stat_at(int dirfd, u64 user, u64 ust, bool follow)
{
    struct vfs_path path;
    struct kstat st;
    long rc = lookup_at(dirfd, user, follow, &path);

    if (rc < 0)
        return rc;
    vfs_stat_inode(path.dentry->d_inode, &st);
    vfs_path_put(&path);
    return copy_to_user(ust, &st, sizeof(st)) < 0 ? -EFAULT : 0;
}

long sc_stat(struct syscall_regs *r)
{
    return stat_at(AT_FDCWD, arg0(r), arg1(r), true);
}

long sc_lstat(struct syscall_regs *r)
{
    return stat_at(AT_FDCWD, arg0(r), arg1(r), false);
}

long sc_fstatat(struct syscall_regs *r)
{
    u32 flags = (u32)arg3(r);

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    return stat_at((int)(s32)arg0(r), arg1(r), arg2(r), !(flags & AT_SYMLINK_NOFOLLOW));
}

/* With mode 0, only whether the file exists. */
static long access_at(int dirfd, u64 user, u32 mode, u32 flags)
{
    struct vfs_inode *in;
    struct vfs_path path;
    long rc;

    if (mode & ~(u32)(R_OK | W_OK | X_OK) || flags & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW))
        return -EINVAL;
    rc = lookup_at(dirfd, user, !(flags & AT_SYMLINK_NOFOLLOW), &path);
    if (rc < 0)
        return rc;
    in = path.dentry->d_inode;
    rc = flags & AT_EACCESS ? vfs_permission(in, mode) : vfs_permission_real(in, mode);
    if (rc == 0 && (mode & W_OK))
        rc = vfs_may_write(&path);
    vfs_path_put(&path);
    return rc;
}

long sc_access(struct syscall_regs *r)
{
    return access_at(AT_FDCWD, arg0(r), (u32)arg1(r), 0);
}

long sc_faccessat(struct syscall_regs *r)
{
    return access_at((int)(s32)arg0(r), arg1(r), (u32)arg2(r), (u32)arg3(r));
}

long sc_readlink(struct syscall_regs *r)
{
    size_t size = MIN((size_t)arg2(r), (size_t)VFS_PATH_MAX);
    struct vfs_path path;
    char *target;
    long rc;

    if (!size)
        return -EINVAL;
    rc = lookup_at(AT_FDCWD, arg0(r), false, &path);
    if (rc < 0)
        return rc;
    target = kmalloc(size);
    rc = target ? vfs_readlink(&path, target, size) : -ENOMEM;
    vfs_path_put(&path);
    /* Without a terminator: the length is the return value. */
    if (rc > 0 && copy_to_user(arg1(r), target, (size_t)rc) < 0)
        rc = -EFAULT;
    kfree(target, size);
    return rc;
}

/* ------------------------------------------------------- working directory -- */

long sc_chdir(struct syscall_regs *r)
{
    struct vfs_path path;
    long rc = lookup_at(AT_FDCWD, arg0(r), true, &path);

    if (rc < 0)
        return rc;
    rc = vfs_set_cwd(&path);
    vfs_path_put(&path);
    return rc;
}

long sc_fchdir(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    rc = vfs_file_is_fs(f) ? vfs_set_cwd(&f->path) : -ENOTDIR;
    file_put(f);
    return rc;
}

long sc_getcwd(struct syscall_regs *r)
{
    size_t size = MIN((size_t)arg1(r), (size_t)VFS_PATH_MAX);
    char *buf;
    long rc;

    if (!size)
        return -EINVAL;
    buf = kmalloc(size);
    if (!buf)
        return -ENOMEM;
    rc = vfs_getcwd(buf, size);
    if (rc >= 0)
        rc = copy_to_user(arg0(r), buf, (size_t)rc + 1) < 0 ? -EFAULT : 0;
    kfree(buf, size);
    return rc;
}

/* ------------------------------------------------------------------- names -- */

static long mkdir_at(int dirfd, u64 user, u32 mode)
{
    struct at at;
    long rc = at_get(&at, dirfd, user);

    if (rc < 0)
        return rc;
    rc = vfs_mkdir(&at.base, at.path, new_mode(mode));
    at_put(&at);
    return rc;
}

long sc_mknodat(struct syscall_regs *r)
{
    u32 type = (u32)arg2(r) & VFS_IFMT, rdev = (u32)arg3(r);
    u32 mode = new_mode((u32)arg2(r)) | (type ? type : VFS_IFREG);
    struct vfs_path path;
    struct at at;
    long rc;

    switch (type) {
    case 0:
    case VFS_IFREG:
    case VFS_IFIFO:
    case VFS_IFSOCK:
        rdev = 0;
        break;
    case VFS_IFCHR:
    case VFS_IFBLK:
        if (!capable(CAP_MKNOD))
            return -EPERM;
        break;
    case VFS_IFDIR:
        return -EPERM;
    default:
        return -EINVAL;
    }
    rc = at_get(&at, (int)(s32)arg0(r), arg1(r));
    if (rc < 0)
        return rc;
    if ((mode & VFS_IFMT) == VFS_IFREG) {
        rc = vfs_create(&at.base, at.path, mode, &path);
        if (rc == 0)
            vfs_path_put(&path);
    } else {
        rc = vfs_mknod(&at.base, at.path, mode, rdev);
    }
    at_put(&at);
    return rc;
}

long sc_mkdir(struct syscall_regs *r)
{
    return mkdir_at(AT_FDCWD, arg0(r), (u32)arg1(r));
}

long sc_mkdirat(struct syscall_regs *r)
{
    return mkdir_at((int)(s32)arg0(r), arg1(r), (u32)arg2(r));
}

static long remove_at(int dirfd, u64 user, bool dir)
{
    struct at at;
    long rc = at_get(&at, dirfd, user);

    if (rc < 0)
        return rc;
    rc = dir ? vfs_rmdir(&at.base, at.path) : vfs_unlink(&at.base, at.path);
    at_put(&at);
    return rc;
}

long sc_rmdir(struct syscall_regs *r)
{
    return remove_at(AT_FDCWD, arg0(r), true);
}

long sc_unlink(struct syscall_regs *r)
{
    return remove_at(AT_FDCWD, arg0(r), false);
}

long sc_unlinkat(struct syscall_regs *r)
{
    u32 flags = (u32)arg2(r);

    if (flags & ~AT_REMOVEDIR)
        return -EINVAL;
    return remove_at((int)(s32)arg0(r), arg1(r), flags & AT_REMOVEDIR);
}

/* rename(2) and link(2), which take the same arguments. */
typedef int (*two_paths_fn)(const struct vfs_path *obase, const char *oldpath,
                            const struct vfs_path *nbase, const char *newpath);

static long two_paths_at(two_paths_fn fn, int odirfd, u64 uold, int ndirfd, u64 unew)
{
    struct at from, to;
    long rc = at_get(&from, odirfd, uold);

    if (rc < 0)
        return rc;
    rc = at_get(&to, ndirfd, unew);
    if (rc == 0) {
        rc = fn(&from.base, from.path, &to.base, to.path);
        at_put(&to);
    }
    at_put(&from);
    return rc;
}

long sc_rename(struct syscall_regs *r)
{
    return two_paths_at(vfs_rename, AT_FDCWD, arg0(r), AT_FDCWD, arg1(r));
}

long sc_renameat(struct syscall_regs *r)
{
    return two_paths_at(vfs_rename, (int)(s32)arg0(r), arg1(r), (int)(s32)arg2(r),
                        arg3(r));
}

long sc_link(struct syscall_regs *r)
{
    return two_paths_at(vfs_link, AT_FDCWD, arg0(r), AT_FDCWD, arg1(r));
}

long sc_symlink(struct syscall_regs *r)
{
    char *target;
    struct at at;
    long rc = path_from_user(arg0(r), &target);

    if (rc < 0)
        return rc;
    rc = at_get(&at, AT_FDCWD, arg1(r));
    if (rc == 0) {
        rc = vfs_symlink(target, &at.base, at.path);
        at_put(&at);
    }
    path_free(target);
    return rc;
}

/* -------------------------------------------------------------- attributes -- */

static long setattr_at(int dirfd, u64 user, bool follow, const struct vfs_attr *attr)
{
    struct vfs_path path;
    long rc = lookup_at(dirfd, user, follow, &path);

    if (rc < 0)
        return rc;
    rc = vfs_setattr(&path, attr);
    vfs_path_put(&path);
    return rc;
}

static long setattr_fd(int fd, const struct vfs_attr *attr)
{
    struct file *f = fd_get(caller(), fd);
    long rc;

    if (!f)
        return -EBADF;
    rc = vfs_file_is_fs(f) ? vfs_setattr(&f->path, attr) : -EINVAL;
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

    return setattr_at(AT_FDCWD, arg0(r), true, &attr);
}

/* A link has no permissions of its own, so there is no flag for it. */
long sc_fchmodat(struct syscall_regs *r)
{
    struct vfs_attr attr = { .valid = VFS_ATTR_MODE, .mode = (u32)arg2(r) };

    if (arg3(r))
        return -EINVAL;
    return setattr_at((int)(s32)arg0(r), arg1(r), true, &attr);
}

long sc_fchmod(struct syscall_regs *r)
{
    struct vfs_attr attr = { .valid = VFS_ATTR_MODE, .mode = (u32)arg1(r) };

    return setattr_fd((int)(s32)arg0(r), &attr);
}

long sc_chown(struct syscall_regs *r)
{
    struct vfs_attr attr = owner_attr((u32)arg1(r), (u32)arg2(r));

    return setattr_at(AT_FDCWD, arg0(r), true, &attr);
}

long sc_fchownat(struct syscall_regs *r)
{
    struct vfs_attr attr = owner_attr((u32)arg2(r), (u32)arg3(r));
    u32 flags = (u32)arg4(r);

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    return setattr_at((int)(s32)arg0(r), arg1(r), !(flags & AT_SYMLINK_NOFOLLOW), &attr);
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
    if (ts[0].tv_nsec == UTIME_NOW && ts[1].tv_nsec == UTIME_NOW)
        attr->valid |= VFS_ATTR_NOW;
    return 0;
}

/* utimensat(dirfd, path, times, flags). Without a path it is about the file
 * `dirfd` itself, which is how futimens(3) works. */
long sc_utimensat(struct syscall_regs *r)
{
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg3(r);
    struct vfs_attr attr = { 0 };
    long rc;

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    rc = times_from_user(arg2(r), &attr);
    if (rc < 0)
        return rc;
    if (!arg1(r))
        return flags ? -EINVAL : setattr_fd(dirfd, &attr);
    return setattr_at(dirfd, arg1(r), !(flags & AT_SYMLINK_NOFOLLOW), &attr);
}

/* -------------------------------------------------------------------- size -- */

long sc_truncate(struct syscall_regs *r)
{
    s64 len = (s64)arg1(r);
    struct vfs_path path;
    long rc;

    if (len < 0)
        return -EINVAL;
    rc = lookup_at(AT_FDCWD, arg0(r), true, &path);
    if (rc < 0)
        return rc;
    rc = vfs_permission(path.dentry->d_inode, W_OK);
    if (rc == 0)
        rc = vfs_may_write(&path);
    if (rc == 0)
        rc = limits_check_size(path.dentry->d_inode, (u64)len);
    if (rc == 0)
        rc = vfs_truncate_inode(path.dentry->d_inode, (u64)len);
    vfs_path_put(&path);
    return rc;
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
        rc = limits_check_size(in, (u64)len);
    if (rc == 0)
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
        rc = mode & FALLOC_FL_PUNCH_HOLE
                 ? 0 : limits_check_size(vfs_file_inode(f), (u64)off + (u64)len);
    if (rc == 0)
        rc = vfs_fallocate_inode(vfs_file_inode(f), mode, (u64)off, (u64)len);
    file_put(f);
    return rc;
}
