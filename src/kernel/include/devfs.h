/*
 * devfs.h - the filesystem at /dev.
 *
 * A driver adds a node for each of its devices, and the node is there from then
 * on: nothing has to be created on the disk. Opening one gives a file of the
 * driver's own.
 */
#ifndef DEVFS_H
#define DEVFS_H

#include <types.h>
#include <process.h>

struct devfs_node;

/* Open the device: a new file in *out, or an error. Called under vfs_lock(), so
 * the node cannot be removed meanwhile, and it must not sleep. */
typedef int (*devfs_open_fn)(void *data, u32 flags, struct file **out);

/* A directory in /dev, or NULL without memory. */
struct devfs_node *devfs_mkdir(const char *name);

/* A character device in `dir`, or in /dev itself if that is NULL. `rdev` is its
 * number (uapi/device.h). Returns NULL without memory. */
struct devfs_node *devfs_add(struct devfs_node *dir, const char *name, u32 perm,
                             u32 rdev, devfs_open_fn open, void *data);
/* The same for a block device, in /dev itself. */
struct devfs_node *devfs_add_block(const char *name, u32 perm, u32 rdev,
                                   devfs_open_fn open, void *data);
/* A symbolic link in /dev. `target` has to stay. Returns NULL without memory. */
struct devfs_node *devfs_link(const char *name, const char *target);
void devfs_remove(struct devfs_node *node);

/* Open the device with this number and type, as through its node here. -ENXIO if there is
 * none. Under vfs_lock(). */
int devfs_open_number(u32 rdev, u32 mode, u32 flags, struct file **out);

/* Find the device with this number, and the type in `mode` (VFS_IFCHR or VFS_IFBLK).
 * Its path below /dev goes to `buf`. Under vfs_lock(). */
bool devfs_path_of(u32 rdev, u32 mode, char *buf, size_t size);

#endif /* DEVFS_H */
