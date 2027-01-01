/*
 * sys/statfs.h - information about a mounted filesystem, as Linux gives it.
 */
#ifndef SYS_STATFS_H
#define SYS_STATFS_H

#include <uapi/mount.h>

#ifdef __cplusplus
extern "C" {
#endif

int statfs(const char *path, struct statfs *buf);
int fstatfs(int fd, struct statfs *buf);

#ifdef __cplusplus
}
#endif

#endif /* SYS_STATFS_H */
