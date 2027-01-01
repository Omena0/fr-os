# VFS API

## Path Resolution

Every system call with a path begins with `vfs_lookup()` (`src/kernel/fs/vfs/path.c`), which
gives a `struct vfs_path`, a mount and a dentry:

1. Start at `/` for an absolute path, and otherwise at the working directory, or at the directory descriptor that the `*at` calls take.
2. For each component: take the dentry with that name from the parent, or call `inode_ops.lookup()` and keep what it finds.
3. If something is mounted there, go on at the root of that mount. `..` at such a root goes back.
4. Follow symbolic links, at most 40 (`ELOOP`).

A path can have 4095 bytes, and a name 255 (`ENAMETOOLONG`). `vfs_lock()` is held for the
whole lookup; the design for many CPUs is RCU for readers.

## `open` Path

`sys_open(path, flags, mode)`:

1. Path resolution → `struct vfs_path`.
2. If `O_CREAT` and file not found: call `inode_ops.create()`.
3. Permission check (uid/gid + mode bits + capabilities).
4. Call `file_ops.open()` (filesystem-specific open logic).
5. Allocate `struct file`, set `f_flags`, `f_pos = 0`, set `f_ops` from inode.
6. Install `struct file` in the process's file descriptor table.
7. Return the file descriptor integer.

## `read` / `write` Path

`sys_read(fd, buf, len)`:

1. Look up `struct file *` from the fd table.
2. Permission check (`O_RDONLY` or `O_RDWR`).
3. Call `file_ops.read(file, buf, len, &file->f_pos)`.
4. For page-cached files: locate the page cache for `(inode, offset/PAGE_SIZE)`. Copy data from the page to `buf` via `copy_to_user`. Pages that are missing are read first. See [page-cache.md](page-cache.md).
5. Update `f_pos`.

`sys_write(fd, buf, len)`:

1. Look up `struct file *`.
2. Call `file_ops.write(file, buf, len, &file->f_pos)`.
3. For page-cached files: write into the page cache page (marking it dirty). It is written to the disk later, or by `fsync`.
4. Update `f_pos`, update inode `i_mtime`.

## `stat` Path

`sys_stat(path, statbuf)`:

1. Path resolution → `struct vfs_path`, and its inode.
2. Fill in the attributes from the inode. For a filesystem that others change too, call `inode_ops.refresh` first.
3. `copy_to_user(statbuf, &stat, sizeof(stat))`.

## `mmap` on Files

Not implemented yet: `mmap` has anonymous memory only. This is the plan.

`sys_mmap(..., fd, offset)` for file-backed mappings:

1. Look up `struct file *`.
2. Call `file_ops.mmap(file, vma)` — filesystem sets the VMA's fault handler to `page_cache_fault`.
3. On page fault: the fault handler reads the page from the page cache (or disk) and maps it into the process page table.
4. `MAP_SHARED`: writes go directly to the page cache (dirty bit set). `MAP_PRIVATE`: COW copy on write.

## `ioctl` Path

`sys_ioctl(fd, cmd, arg)`:

1. Look up `struct file *`.
2. Call `file_ops.ioctl(file, cmd, arg)`.
3. The filesystem or device driver handles the command. Returns 0 on success, negative errno on error.

## `poll` / `epoll`

`sys_poll(fds, nfds, timeout)`:

1. For each fd: call `file_ops.poll(file, poll_table)`.
2. The poll operation adds the current thread to the file's wait queue (for wakeup on event).
3. Returns a bitmask of ready events (POLLIN, POLLOUT, POLLERR).
4. If no events: sleep until timeout or any file becomes ready.

`epoll` is an efficient O(1) event notification mechanism for large fd sets. It maintains a persistent interest list and delivers events only for ready fds. Backed by an rbtree for fd tracking and a doubly-linked list for ready events.

## Related Documents

- [vfs-layer.md](vfs-layer.md)
- [page-cache.md](page-cache.md)
- [dentry-cache.md](dentry-cache.md)
- [ipc/fd-abstraction.md](../ipc/fd-abstraction.md)
- [syscalls/file-syscalls.md](../syscalls/file-syscalls.md)
