/*
 * pipe.h - a queue of bytes with descriptors for both ends.
 *
 * Every pipe belongs to an inode of type VFS_IFIFO, and exists for as long as somebody has
 * that open. mkfifo(3) makes one with a name. That of pipe(2) has none, but can be opened
 * once more through /proc/<pid>/fd.
 */
#ifndef PIPE_H
#define PIPE_H

#include <types.h>

struct file;
struct vfs_path;

/* open(2) of such an inode. Waits for somebody at the other end, unless `flags` has
 * O_NONBLOCK or the inode has no name. Not under vfs_lock(). */
int pipe_open(const struct vfs_path *path, u32 flags, struct file **out);

/* Both ends of a new pipe without a name: [0] is for reading. */
int pipe_create(u32 flags, struct file *ends[2]);

#endif /* PIPE_H */
