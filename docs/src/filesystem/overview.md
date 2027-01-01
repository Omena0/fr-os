# Filesystem Overview

## Architecture

The filesystem subsystem has three layers:

```
Applications (syscalls: open, read, write, stat, ...)
        ↓
VFS (Virtual File System) — filesystem-independent abstraction
        ↓
Filesystem drivers (ext4, tmpfs, procfs, ...)
        ↓
Block device layer (bio queues, caching)
        ↓
Storage drivers (virtio-blk, IDE, NVMe ...)
```

This layered model allows multiple filesystem types to coexist under a single unified interface.

## VFS

The VFS is a set of abstract data types and interfaces that every filesystem driver must implement. Userspace never interacts with filesystem drivers directly — all file operations go through VFS.

Key VFS abstractions:

- **Inode**: Represents a file system object (file, directory, symlink, device). Contains metadata (permissions, timestamps, size) but not the filename.
- **Dentry**: Directory entry. Associates a name with an inode. Dentries form the directory tree.
- **File**: An open file descriptor. References a dentry + current offset + flags.
- **Superblock**: Represents a mounted filesystem. Contains filesystem-wide metadata and a pointer to the filesystem driver's operations.

See [vfs-layer.md](vfs-layer.md) and [vfs-api.md](vfs-api.md).

## ext4

The primary on-disk filesystem is a subset of ext4:

- Journaling (metadata journal, `data=ordered`).
- Extents-based block mapping (not legacy indirect blocks).
- Large file support.
- Directory indexing via HTree (for large directories).

See [ext4-overview.md](ext4-overview.md), [ext4-journaling.md](ext4-journaling.md), [ext4-extents.md](ext4-extents.md).

## Caches

Three distinct caches reduce disk I/O:

| Cache | Contents | Indexed by |
|---|---|---|
| Page cache | File data (4 KB pages) | (inode, page_offset) |
| Inode cache | `struct vfs_inode` objects | (superblock, inode number) |
| Dentry cache | `struct dentry` objects | (parent dentry, filename) |

The page cache shrinks when memory is needed. The other two do not yet. See [page-cache.md](page-cache.md), [inode-cache.md](inode-cache.md), [dentry-cache.md](dentry-cache.md).

## Mount System

The VFS supports a hierarchical mount tree rooted at `/`. Any directory can be a mount point. Multiple filesystems are visible simultaneously under a single namespace. See [mount-system.md](mount-system.md).

## File Descriptor Abstraction

All open files are represented as `struct file` objects referenced by integer file descriptors in the process's file descriptor table. This abstraction is uniform across all filesystem types, pipes, sockets, and device files.

## Performance

Fast path (sequential read, page cache hit):

1. `read` syscall → VFS `file_read` → page cache lookup → `copy_to_user`.
2. No disk I/O. Latency dominated by `copy_to_user`.
3. One lock, `vfs_lock()`.

## Related Documents

- [vfs-layer.md](vfs-layer.md)
- [vfs-api.md](vfs-api.md)
- [ext4-overview.md](ext4-overview.md)
- [ext4-journaling.md](ext4-journaling.md)
- [ext4-extents.md](ext4-extents.md)
- [page-cache.md](page-cache.md)
- [inode-cache.md](inode-cache.md)
- [dentry-cache.md](dentry-cache.md)
- [mount-system.md](mount-system.md)
- [host-share.md](host-share.md)

## Implementation Status

The VFS and block interfaces above are the target. What the tree has today:

- **Block layer.** `src/kernel/include/block.h`, with drivers for virtio disks and for
  IDE. See [storage-driver.md](../drivers/storage-driver.md).
- **Root filesystem.** ext4, as [ext4-overview.md](ext4-overview.md) describes it, or else
  FrFS. It is the first disk with such a volume, and read-only if the disk is.
- **FrFS** (`src/kernel/fs/frfs.c`, formatted by `tools/mkfs.py`) is a small filesystem of
  our own: 4 KiB blocks, 128-byte inodes, 12 direct block pointers plus one
  single-indirect block, so at most 4 MiB for each file. There is no journal; writes are
  ordered so that a crash can leak space but not corrupt the tree.
  `make FS_TYPE=frfs` builds a root filesystem of this kind, and `tools/fsck_frfs.py`
  checks one.
- **Directories of the host**, over 9P: at `/host`, or as the root. See
  [host-share.md](host-share.md).
- **VFS surface.** The root, a ramfs at `/tmp`, the devices at `/dev` and what the host
  shares are mounted at boot, and anything else with `mount`.
  Dentries and inodes are cached without eviction, so each on-disk inode exists
  once in memory. File data of ext4 and ramfs is in the page cache, and the metadata of
  ext4 in a cache of blocks with a limited size. An unlinked file keeps its storage until its last descriptor closes. One lock,
  `vfs_lock()`, covers all of it.
- **Writing back.** The kernel thread `writeback` calls `super_ops.writeback` of each mount
  every 5 seconds. Before the system shuts down, `vfs_stop()` calls `super_ops.stop`, which
  writes everything and leaves nothing to recover.
- **Boot image.** `filesystem/` is packed into `build/fs.img`, which run.sh
  attaches as a virtio disk. Programs the build produces are installed in
  `filesystem/bin/`; files added there by hand are packed and left alone.
  `init`'s `run` searches `PATH` (default `/bin:/usr/bin`).

The eviction of dentries and inodes is a design target, not current behaviour.
