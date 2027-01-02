/*
 * dirent.h - directory streams over SYS_getdents.
 */
#ifndef DIRENT_H
#define DIRENT_H

#include <sys/types.h>
#include <uapi/dirent.h>     /* DT_* */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct __dirstream DIR;

struct dirent {
    unsigned long  d_ino;
    unsigned long  d_off;
    unsigned short d_reclen;
    unsigned char  d_type;
    char           d_name[256];
};

#define d_fileno d_ino          /* as BSD calls it */

DIR *opendir(const char *name);
DIR *fdopendir(int fd);         /* which then belongs to the stream */
int dirfd(DIR *dirp);
void rewinddir(DIR *dirp);
struct dirent *readdir(DIR *dirp);
int closedir(DIR *dirp);

/* All entries that `wanted` takes, sorted with `compare`. Both can be NULL. The array and each
 * of its entries are from malloc(). Returns how many there are. */
int scandir(const char *path, struct dirent ***result,
            int (*wanted)(const struct dirent *),
            int (*compare)(const struct dirent **, const struct dirent **));
int alphasort(const struct dirent **a, const struct dirent **b);

#ifdef __cplusplus
}
#endif

#endif /* DIRENT_H */
