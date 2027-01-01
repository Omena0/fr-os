/*
 * sys/statvfs.h - information about a mounted filesystem, as POSIX has it.
 */
#ifndef SYS_STATVFS_H
#define SYS_STATVFS_H

#include <uapi/mount.h>         /* ST_RDONLY and ST_NOSUID */

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long fsblkcnt_t;
typedef unsigned long fsfilcnt_t;

struct statvfs {
    unsigned long f_bsize;
    unsigned long f_frsize;     /* the unit of the numbers of blocks */
    fsblkcnt_t f_blocks;
    fsblkcnt_t f_bfree;
    fsblkcnt_t f_bavail;
    fsfilcnt_t f_files;
    fsfilcnt_t f_ffree;
    fsfilcnt_t f_favail;
    unsigned long f_fsid;
    unsigned long f_flag;
    unsigned long f_namemax;
};

int statvfs(const char *path, struct statvfs *buf);
int fstatvfs(int fd, struct statvfs *buf);

#ifdef __cplusplus
}
#endif

#endif /* SYS_STATVFS_H */
