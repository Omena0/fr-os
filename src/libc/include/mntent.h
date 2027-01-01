/*
 * mntent.h - lists of mounts, such as /proc/mounts and /etc/fstab.
 */
#ifndef _MNTENT_H
#define _MNTENT_H

#include <stdio.h>

#define MOUNTED     "/proc/mounts"
#define MNTTAB      "/etc/fstab"

struct mntent {
    char *mnt_fsname;       /* the device, or what else the filesystem is made from */
    char *mnt_dir;
    char *mnt_type;
    char *mnt_opts;         /* separated by commas */
    int   mnt_freq;
    int   mnt_passno;
};

FILE *setmntent(const char *path, const char *mode);
/* The next one, or NULL. It is valid until the next call. */
struct mntent *getmntent(FILE *stream);
struct mntent *getmntent_r(FILE *stream, struct mntent *out, char *buf, int size);
int endmntent(FILE *stream);        /* returns 1 */
/* Where `option` is in mnt_opts, or NULL. */
char *hasmntopt(const struct mntent *mount, const char *option);

#endif /* _MNTENT_H */
