/*
 * stat.c - stat-family wrappers.
 *
 * fstat, stat, lstat, mkdir, chmod, fchmod, chown and fchown all route
 * through the kernel's VFS (the fd- and path-based variants resolve the
 * same inode). from_kstat marshals the kernel kstat into the libc stat.
 */
#include <sys/stat.h>
#include <sys/syscall.h>
#include <uapi/syscall.h>
#include <errno.h>
#include <sys/time.h>
#include <utime.h>
#include <string.h>

extern int sys_stat(const char *path, struct kstat *st);
extern int sys_lstat(const char *path, struct kstat *st);
extern int sys_fstatat(int dirfd, const char *path, struct kstat *st,
                       int flags);
extern int sys_fstat(int fd, struct kstat *st);
extern int sys_mkdir(const char *path, unsigned int mode);
extern int sys_mkdirat(int dirfd, const char *path, unsigned int mode);
extern int sys_mknodat(int dirfd, const char *path, unsigned int mode, unsigned int dev);
extern int sys_chmod(const char *path, unsigned int mode);
extern int sys_fchmod(int fd, unsigned int mode);
extern int sys_chown(const char *path, int uid, int gid);
extern int sys_fchown(int fd, int uid, int gid);
extern int sys_fchmodat(int dirfd, const char *path, mode_t mode, int flags);
extern int sys_fchownat(int dirfd, const char *path, uid_t uid, gid_t gid, int flags);
extern mode_t sys_umask(mode_t mask);
extern int sys_utimensat(int dirfd, const char *path,
                         const struct timespec *times, int flags);

static int from_kstat(const struct kstat *k, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_ino = k->ino;
    st->st_mode = k->mode;
    st->st_nlink = k->nlink;
    st->st_uid = k->uid;
    st->st_gid = k->gid;
    st->st_size = k->size;
    st->st_blksize = k->blksize;
    st->st_blocks = k->blocks;
    st->st_atim = (struct timespec){ k->atime_sec, (long)k->atime_nsec };
    st->st_mtim = (struct timespec){ k->mtime_sec, (long)k->mtime_nsec };
    st->st_ctim = (struct timespec){ k->ctime_sec, (long)k->ctime_nsec };
    st->st_rdev = (dev_t)k->rdev;
    st->st_dev = k->dev;
    return 0;
}

int stat(const char *path, struct stat *buf)
{
    struct kstat k;

    if (sys_stat(path, &k) < 0)
        return -1;
    return from_kstat(&k, buf);
}

int lstat(const char *path, struct stat *buf)
{
    struct kstat k;

    if (sys_lstat(path, &k) < 0)
        return -1;
    return from_kstat(&k, buf);
}

int fstat(int fd, struct stat *buf)
{
    struct kstat k;

    if (sys_fstat(fd, &k) < 0)
        return -1;
    return from_kstat(&k, buf);
}

int fstatat(int dirfd, const char *path, struct stat *buf, int flags)
{
    struct kstat k;

    if (sys_fstatat(dirfd, path, &k, flags) < 0)
        return -1;
    return from_kstat(&k, buf);
}

int mkdir(const char *path, mode_t mode)
{
    return sys_mkdir(path, mode);
}

int mkdirat(int dirfd, const char *path, mode_t mode)
{
    return sys_mkdirat(dirfd, path, mode);
}

int mknodat(int dirfd, const char *path, mode_t mode, dev_t dev)
{
    return sys_mknodat(dirfd, path, mode, dev);
}

int mknod(const char *path, mode_t mode, dev_t dev)
{
    return mknodat(AT_FDCWD, path, mode, dev);
}

int mkfifoat(int dirfd, const char *path, mode_t mode)
{
    return mknodat(dirfd, path, (mode & 07777) | S_IFIFO, 0);
}

int mkfifo(const char *path, mode_t mode)
{
    return mkfifoat(AT_FDCWD, path, mode);
}

int chmod(const char *path, mode_t mode)
{
    return sys_chmod(path, mode);
}

int fchmod(int fd, mode_t mode)
{
    return sys_fchmod(fd, mode);
}

int chown(const char *path, uid_t owner, gid_t group)
{
    return sys_chown(path, owner, group);
}

int fchmodat(int dirfd, const char *path, mode_t mode, int flags)
{
    return sys_fchmodat(dirfd, path, mode, flags);
}

mode_t umask(mode_t mask)
{
    return sys_umask(mask);
}

int fchownat(int dirfd, const char *path, uid_t owner, gid_t group, int flags)
{
    return sys_fchownat(dirfd, path, owner, group, flags);
}

int lchown(const char *path, uid_t owner, gid_t group)
{
    return sys_fchownat(AT_FDCWD, path, owner, group, AT_SYMLINK_NOFOLLOW);
}

int fchown(int fd, uid_t owner, gid_t group)
{
    return sys_fchown(fd, owner, group);
}

int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
{
    if (!path) {
        errno = EFAULT;     /* the kernel would take it for futimens() */
        return -1;
    }
    return sys_utimensat(dirfd, path, times, flags);
}

int futimens(int fd, const struct timespec times[2])
{
    return sys_utimensat(fd, NULL, times, 0);
}

int utimes(const char *path, const struct timeval times[2])
{
    struct timespec ts[2];

    if (!times)
        return utimensat(AT_FDCWD, path, NULL, 0);
    for (int i = 0; i < 2; i++)
        ts[i] = (struct timespec){ times[i].tv_sec, times[i].tv_usec * 1000L };
    return utimensat(AT_FDCWD, path, ts, 0);
}

int utime(const char *path, const struct utimbuf *times)
{
    struct timespec ts[2];

    if (!times)
        return utimensat(AT_FDCWD, path, NULL, 0);
    ts[0] = (struct timespec){ times->actime, 0 };
    ts[1] = (struct timespec){ times->modtime, 0 };
    return utimensat(AT_FDCWD, path, ts, 0);
}
