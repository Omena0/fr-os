/*
 * uapi/mount.h - flags of mount(2) and umount2(2), and what statfs(2) returns. The
 * values are those of Linux.
 */
#ifndef UAPI_MOUNT_H
#define UAPI_MOUNT_H

#include <stdint.h>

/* How a filesystem can be used at this place. */
#define MS_RDONLY       (1u << 0)
#define MS_NOSUID       (1u << 1)
#define MS_NODEV        (1u << 2)       /* devices cannot be opened */
#define MS_NOEXEC       (1u << 3)       /* programs cannot be run */
#define MS_SYNCHRONOUS  (1u << 4)       /* write(2) returns when it is on the disk */
#define MS_NOATIME      (1u << 10)
#define MS_NODIRATIME   (1u << 11)
#define MS_RELATIME     (1u << 21)      /* the default */
#define MS_STRICTATIME  (1u << 24)      /* every read changes the access time */

/* What mount(2) does instead of mounting a new filesystem. */
#define MS_REMOUNT      (1u << 5)       /* change the flags; with MS_BIND of this place */
#define MS_BIND         (1u << 12)      /* show the directory `source` here too */
#define MS_MOVE         (1u << 13)      /* move the mount at `source` here */
#define MS_PRIVATE      (1u << 18)      /* which every mount is already */

#define MS_REC          (1u << 14)      /* with MS_BIND: also what is mounted below */
#define MS_SILENT       (1u << 15)

/* umount2(2) */
#define MNT_FORCE       0x1             /* only for filesystems over a network */
#define MNT_DETACH      0x2             /* take it out now, and end it with its last user */
#define UMOUNT_NOFOLLOW 0x8             /* do not follow a symbolic link */

struct statfs {
    int64_t  f_type;
    int64_t  f_bsize;
    uint64_t f_blocks;      /* in units of f_bsize */
    uint64_t f_bfree;
    uint64_t f_bavail;      /* without those that are reserved */
    uint64_t f_files;       /* inodes, or 0 if there is no fixed number */
    uint64_t f_ffree;
    int32_t  f_fsid[2];
    int64_t  f_namelen;
    int64_t  f_frsize;
    int64_t  f_flags;       /* ST_* */
    int64_t  f_spare[4];
};

#define ST_RDONLY       0x0001
#define ST_NOSUID       0x0002
#define ST_NODEV        0x0004
#define ST_NOEXEC       0x0008
#define ST_SYNCHRONOUS  0x0010
#define ST_NOATIME      0x0400
#define ST_NODIRATIME   0x0800
#define ST_RELATIME     0x1000

#endif /* UAPI_MOUNT_H */
