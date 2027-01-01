/*
 * mount.c - mount(2) and its relatives.
 */
#include <stddef.h>
#include <sys/mount.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>

extern int sys_mount(const char *source, const char *target, const char *type,
                     unsigned long flags, const void *data);
extern int sys_umount2(const char *target, int flags);
extern int sys_statfs(const char *path, struct statfs *buf);
extern int sys_fstatfs(int fd, struct statfs *buf);

int mount(const char *source, const char *target, const char *type,
          unsigned long flags, const void *data)
{
    return sys_mount(source, target, type, flags, data);
}

int umount2(const char *target, int flags)
{
    return sys_umount2(target, flags);
}

int umount(const char *target)
{
    return sys_umount2(target, 0);
}

int statfs(const char *path, struct statfs *buf)
{
    return sys_statfs(path, buf);
}

int fstatfs(int fd, struct statfs *buf)
{
    return sys_fstatfs(fd, buf);
}

static int to_statvfs(int rc, const struct statfs *from, struct statvfs *to)
{
    if (rc < 0)
        return rc;
    *to = (struct statvfs){
        .f_bsize = (unsigned long)from->f_bsize,
        .f_frsize = (unsigned long)from->f_frsize,
        .f_blocks = from->f_blocks,
        .f_bfree = from->f_bfree,
        .f_bavail = from->f_bavail,
        .f_files = from->f_files,
        .f_ffree = from->f_ffree,
        .f_favail = from->f_ffree,
        .f_fsid = (unsigned int)from->f_fsid[0],
        .f_flag = (unsigned long)from->f_flags,
        .f_namemax = (unsigned long)from->f_namelen,
    };
    return 0;
}

int statvfs(const char *path, struct statvfs *buf)
{
    struct statfs st;

    return to_statvfs(sys_statfs(path, &st), &st, buf);
}

int fstatvfs(int fd, struct statvfs *buf)
{
    struct statfs st;

    return to_statvfs(sys_fstatfs(fd, &st), &st, buf);
}
