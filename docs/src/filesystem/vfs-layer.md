# VFS Layer

## Overview

The Virtual File System (VFS) is between the system calls and the filesystems. It knows
the tree of names, the open files and what is mounted where; a filesystem only has to
read and change what is on its disk.

It is in `src/kernel/fs/vfs/`, one file for each subject:

| File | What |
|---|---|
| `vfs.c` | The lock, the kinds of filesystems, what is mounted at boot |
| `inode.c`, `dentry.c` | Inodes and names in memory |
| `mount.c` | Superblocks and mounts. See [mount-system.md](mount-system.md) |
| `path.c` | From a path to a mount and a dentry, and back |
| `names.c` | Creating, removing and renaming |
| `file.c` | Open files: reading, writing, attributes |
| `sync.c` | Writing back |

The structures and their rules are in `src/kernel/include/vfs.h`, and not repeated here.

## Objects

| Structure | One for each | Found by |
|---|---|---|
| `struct vfs_super` | Filesystem in use | The mount |
| `struct vfs_inode` | File, directory, link or device | Inode number, in the list of the superblock |
| `struct vfs_dentry` | Name in a directory that was looked up | Name, in the list of the parent |
| `struct vfs_mount` | Place a filesystem is seen at | The dentry it is on |
| `struct vfs_path` | A place: a mount and a dentry. It has no life of its own | - |
| `struct file` (`process.h`) | `open`. Shared by `dup` and `fork` | Descriptor |

All of them count their references. Inodes and dentries stay in memory after their last
user, so a name is read from the disk once; nothing evicts them yet
([inode-cache.md](inode-cache.md), [dentry-cache.md](dentry-cache.md)).

`vfs_lock()` covers all of this and every call of a driver. It nests, and the functions of
the VFS take it themselves.

## What a Filesystem Implements

- `struct fs_type`: its name, and `mount`, which makes a superblock with the root inode.
  Registered with `vfs_register_type()`. With `VFS_ON_DEVICE` it gets a block device.
- `struct super_ops`, all of it optional: `writeback` every few seconds, `stop` before the
  end, `remount`, `statfs`, and `release`.
- `struct inode_ops`: lookup and changes of names, reading and writing by offset, `store`
  for the attributes, and `iput` when an inode leaves the memory. An operation that is
  missing is an error for the program.

The VFS checks the arguments first, so a driver does not have to. `vfs.h` lists what it can
rely on, for example that `rmdir` gets a name that exists and is a directory.

Attributes belong to the VFS: it answers `stat` from the inode, changes the mode, the owner
and the times there, and then calls `store`. A driver calls `vfs_touch()` before it stores
an inode whose contents it has changed, and `vfs_touch_ctime()` when only the inode itself
has changed, for example its link count.

If others change the filesystem too (`VFS_SHARED`, for directories of the host), every name
is looked up by the driver each time.

## Files That Are Not in a Filesystem

A `struct file` has a `struct file_ops`. For files of a filesystem that is
`vfs_file_ops`, which uses the operations of the inode. Pipes, terminals, disks and the
like bring their own. A file with a `size` operation can be read and written at any
position; without one, `lseek` and `pread` are `ESPIPE`.

Devices get their place in the tree from devfs: `inode_ops.open` gives a file that has
nothing more to do with the inode.

## Related Documents

- [vfs-api.md](vfs-api.md)
- [dentry-cache.md](dentry-cache.md)
- [inode-cache.md](inode-cache.md)
- [page-cache.md](page-cache.md)
- [mount-system.md](mount-system.md)
