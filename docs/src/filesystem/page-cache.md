# Page Cache

The page cache (`src/kernel/fs/vfs/pagecache.c`, `pagecache.h`) has the contents of files
that are in memory, in pages of 4 KiB. It is the only copy of file data in the kernel: a
filesystem moves pages between the cache and its storage, and does not keep any itself.
Metadata (inodes, directories, bitmaps) is in the block cache, `src/kernel/fs/buffer.c`.

## Structure

Each `struct vfs_inode` has a `struct page_cache`:

- a radix tree (`radix.h`) of `struct cached_page`, by their number in the file;
- a list of the dirty pages. An inode with any is on the list `s_dirty` of its superblock;
- where a sequential read goes on, for reading ahead.

Pages that nobody uses are on one list for the whole system, the least recently used first.
All of this is under `vfs_lock()`.

## What a Filesystem Provides

| Operation | Purpose |
|---|---|
| `inode_ops.read_pages` | Fill pages that follow each other, up to `PAGECACHE_RUN` (32) |
| `inode_ops.write_pages` | Write pages that follow each other |
| `inode_ops.make_writable` | Prepare for writes of a process that has the page mapped |

ext4 has all of them. A filesystem without `read_pages` can use the cache as its storage, as ramfs
does for `/tmp`: such pages are never dropped or written, and a hole takes no memory. FrFS
writes at once, and updates the pages that there are with `pagecache_update()`. 9P uses the
cache only for mappings that are read, because a file of the host can change at any time
without the guest hearing of it. `mmap` forgets what was read before.

## Reading

`pagecache_read()` copies from the pages and gets the missing ones, with one request for
pages that are neighbours. When a read starts where the last one ended, it reads 32 to 64
pages ahead. That is part of the same call, because disk I/O is synchronous.

## Writing

`pagecache_copy_in()` changes pages and marks them dirty. They are written

- by `fsync` and `fdatasync`, and when ext4 commits a transaction: data goes to the disk
  before the metadata that refers to it (`data=ordered`);
- every 5 seconds, by the kernel thread `writeback`;
- when more than 1/32 of the memory (at most 64 MiB) is dirty, before the next write;
- when memory is needed and no clean page is left.

Pages are sorted by their number first, so that neighbours become one request.

## Memory

The cache may use all memory that nobody else needs:

| Free memory | What happens |
|---|---|
| Less than 1/8 | A new page of a file replaces older ones |
| Less than 1/16 | Processes that need memory make files give up some, so that the kernel keeps a reserve |
| None | The same again, until there is memory or nothing left to drop. Then the process gets `SIGSEGV` |

Pages that a process has mapped are not dropped. Files in `/tmp` cannot be dropped. They get `ENOSPC` when only 1/4 of the memory is free or
could be.

There is no thread that frees memory in the background. Whoever needs it calls
`pagecache_make_free()`: page faults, `fork`, `execve` and the cache itself.

## Related Documents

- [vfs-api.md](vfs-api.md)
- [ext4-journaling.md](ext4-journaling.md)
- [page-reclamation.md](../memory/page-reclamation.md)
