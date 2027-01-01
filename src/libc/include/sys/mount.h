/*
 * sys/mount.h - mounting filesystems (mount(2)).
 */
#ifndef SYS_MOUNT_H
#define SYS_MOUNT_H

#include <uapi/blkdev.h>
#include <uapi/mount.h>

#ifdef __cplusplus
extern "C" {
#endif

int mount(const char *source, const char *target, const char *type,
          unsigned long flags, const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);

#ifdef __cplusplus
}
#endif

#endif /* SYS_MOUNT_H */
