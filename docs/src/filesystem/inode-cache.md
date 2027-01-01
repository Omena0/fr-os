# Inode Cache

An inode is in memory once, whatever number of names and open files it has. The code is in `src/kernel/fs/vfs/inode.c`.

## Finding One

A driver that reads inodes from a storage puts each in a hash table with `vfs_inode_hash(in, key)`. The key is the number that it knows the inode by: the inode number for ext4 and FrFS, and the path of the qid for 9P. Its own function for getting an inode asks `vfs_inode_find(sb, key)` first, and reads it only if that returns `NULL`.

ramfs and devfs have all of their inodes in memory, and need no table.

## How Long It Stays

An inode has a count of references. Each dentry has one, and so does each open file. There is no list of unused inodes: the [dentry cache](dentry-cache.md) keeps the names that were used last, and they keep their inodes. When it drops a name, the inode goes too if that was the last reference.

`vfs_inode_put()` of the last reference

1. takes the inode out of the table and the list of its superblock;
2. writes the dirty pages of a file that still has a name, and drops all its pages;
3. calls `inode_ops.iput`, which frees the storage if there is no link left, and the data of the driver.

## Changes

A driver stores an inode when it changes, and not when it leaves the memory. On ext4 that is a part of a transaction of the [journal](ext4-journaling.md), so many changes are written together.

## Related Documents

- [dentry-cache.md](dentry-cache.md)
- [page-cache.md](page-cache.md)
- [vfs-layer.md](vfs-layer.md)
- [memory/page-reclamation.md](../memory/page-reclamation.md)
