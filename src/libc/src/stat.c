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
#include <string.h>

extern int sys_stat(const char *path, struct kstat *st);
extern int sys_lstat(const char *path, struct kstat *st);
extern int sys_fstatat(int dirfd, const char *path, struct kstat *st,
                       int flags);
extern int sys_fstat(int fd, struct kstat *st);
extern int sys_mkdir(const char *path, unsigned int mode);
extern int sys_mkdirat(int dirfd, const char *path, unsigned int mode);
extern int sys_chmod(const char *path, unsigned int mode);
extern int sys_fchmod(int fd, unsigned int mode);
extern int sys_chown(const char *path, int uid, int gid);
extern int sys_fchown(int fd, int uid, int gid);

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
    st->st_atime = k->atime_sec;
    st->st_mtime = k->mtime_sec;
    st->st_ctime = k->ctime_sec;
    st->st_rdev = (dev_t)k->rdev;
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

int fchown(int fd, uid_t owner, gid_t group)
{
    return sys_fchown(fd, owner, group);
}
