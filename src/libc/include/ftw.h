/* ftw.h - everything in a directory, and in the directories in it. */
#ifndef FTW_H
#define FTW_H

#include <sys/stat.h>

/* What the function gets to see. */
#define FTW_F   0       /* a file */
#define FTW_D   1       /* a directory, before what is in it */
#define FTW_DNR 2       /* a directory that cannot be read */
#define FTW_NS  3       /* stat() failed, so there is nothing in the struct stat */
#define FTW_SL  4       /* a symbolic link, with FTW_PHYS */
#define FTW_DP  5       /* a directory, after what is in it */
#define FTW_SLN 6       /* a symbolic link that leads nowhere */

/* Flags of nftw(). */
#define FTW_PHYS  1     /* do not follow symbolic links */
#define FTW_MOUNT 2     /* stay in this filesystem */
#define FTW_CHDIR 4     /* be in the directory of a file when the function gets it */
#define FTW_DEPTH 8     /* directories come after what is in them */

struct FTW {
    int base;           /* where the name begins in the path */
    int level;          /* 0 for what nftw() was given */
};

/* Stops with the first result that is not 0, and returns it. -1 is also for errors. `fds` is
 * how many directories may be open at the same time. */
int nftw(const char *path,
         int (*fn)(const char *path, const struct stat *st, int type, struct FTW *where),
         int fds, int flags);
int ftw(const char *path, int (*fn)(const char *path, const struct stat *st, int type),
        int fds);

#endif /* FTW_H */
