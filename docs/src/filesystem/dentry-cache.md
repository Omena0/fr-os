# Dentry Cache

A dentry is a name in a directory. Those that were looked up stay in memory, so that a path is found without the driver and the disk. The code is in `src/kernel/fs/vfs/dentry.c`.

## What Is Cached

| Dentry | `d_inode` | In the cache |
|---|---|---|
| In use | set | Somebody has a reference: an open file, a working directory, a mount, or a name below it |
| Unused | set | Only the cache has one. It can be dropped |
| Absent | `NULL` | The driver said that there is no such name. Only `dentry.c` sees these |

A dentry in the cache is in three lists: that of its directory (`d_child`), the hash table by directory and name (`d_hash`), and, while nobody uses it, the list of unused ones (`d_lru`). The cache has one reference, and a dentry has one to its parent. So a directory stays as long as something below it does.

## Lookup

`vfs_child()` finds a name in a directory. If it is not in the cache, it asks `inode_ops.lookup` and remembers the answer, also if that is `ENOENT`. Before a driver adds a name, the VFS calls `vfs_d_expect()`, which forgets that it was absent.

Two flags of a superblock change this:

- `VFS_SHARED`: somebody else changes the filesystem too, such as the host. Every lookup goes to the driver, and a name leaves the cache with its last user.
- `VFS_VOLATILE`: the driver adds names by itself, such as devfs. Absent names are not remembered.

## Dropping Names

A name is dropped when

- it is removed, or replaced by a rename, with everything below it. Who uses it keeps it, but it is not found any more;
- it is not used, and its file has no links left. The storage is free at once;
- there are more names than the limit, one for each 32 pages of memory (from 256 to 65536). The one that was not used for the longest time goes;
- a process needs memory and the [page cache](page-cache.md) has nothing to give (`pagecache_make_free()`). Then 64 go at once;
- the filesystem is unmounted.

With the name goes its inode, unless it is open or has another name, and with that its cached pages. See [inode-cache.md](inode-cache.md).

A rename moves the dentry, so open files and working directories have the new path.

## Mount Points

A dentry with a mount on it has the flag `DCACHE_MOUNTED`, and the mounts in `d_mounts`. The mount has a reference, so it is never dropped. See [mount-system.md](mount-system.md).

## Locking

Everything is under `vfs_lock()`. Lookups without a lock (RCU) are a plan for the time when the VFS has finer locks.

## Related Documents

- [inode-cache.md](inode-cache.md)
- [page-cache.md](page-cache.md)
- [vfs-layer.md](vfs-layer.md)
- [mount-system.md](mount-system.md)
