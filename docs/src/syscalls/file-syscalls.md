# File Syscalls

## Syscall Table: Filesystem (Numbers 64–127)

The numbers are those of `src/include/uapi/syscall.h`.

| Number | Name | Signature | Description |
|---|---|---|---|
| 64 | `sys_open` | `int sys_open(const char *path, int flags, mode_t mode)` | Open or create a file |
| 65 | `sys_close` | `int sys_close(int fd)` | Close a file descriptor |
| 66 | `sys_read` | `ssize_t sys_read(int fd, void *buf, size_t len)` | Read from fd |
| 67 | `sys_write` | `ssize_t sys_write(int fd, const void *buf, size_t len)` | Write to fd |
| 68 | `sys_lseek` | `off_t sys_lseek(int fd, off_t offset, int whence)` | Change file offset |
| 69 | `sys_fstat` | `int sys_fstat(int fd, struct stat *buf)` | Get metadata by fd |
| 70 | `sys_ioctl` | `long sys_ioctl(int fd, unsigned int cmd, unsigned long arg)` | Device control |
| 71 | `sys_getdents` | `int sys_getdents(int fd, struct kdirent *buf, size_t len)` | Read directory entries |
| 72 | `sys_dup` | `int sys_dup(int fd)` | Duplicate to the lowest free descriptor |
| 73 | `sys_fcntl` | `int sys_fcntl(int fd, int cmd, ...)` | File control operations |
| 74 | `sys_dup3` | `int sys_dup3(int fd, int newfd, int flags)` | Duplicate to `newfd` |
| 75 | `sys_poll` | `int sys_poll(struct pollfd *fds, nfds_t n, int timeout_ms)` | Wait for descriptors |
| 76 | `sys_stat` | `int sys_stat(const char *path, struct stat *buf)` | Get file metadata |
| 77 | `sys_lstat` | `int sys_lstat(const char *path, struct stat *buf)` | stat without following symlinks |
| 78 | `sys_access` | `int sys_access(const char *path, int mode)` | Whether the real user may do this with a file |
| 79 | `sys_mkdir` | `int sys_mkdir(const char *path, mode_t mode)` | Create directory |
| 80 | `sys_rmdir` | `int sys_rmdir(const char *path)` | Remove directory |
| 81 | `sys_unlink` | `int sys_unlink(const char *path)` | Remove file |
| 82 | `sys_rename` | `int sys_rename(const char *oldpath, const char *newpath)` | Rename file |
| 83 | `sys_chdir` | `int sys_chdir(const char *path)` | Change the working directory |
| 84 | `sys_getcwd` | `int sys_getcwd(char *buf, size_t len)` | Path of the working directory |
| 85 | `sys_link` | `int sys_link(const char *oldpath, const char *newpath)` | Create hard link |
| 86 | `sys_symlink` | `int sys_symlink(const char *target, const char *path)` | Create symbolic link |
| 87 | `sys_readlink` | `ssize_t sys_readlink(const char *path, char *buf, size_t len)` | Read symlink target |
| 88 | `sys_chmod` | `int sys_chmod(const char *path, mode_t mode)` | Change file permissions |
| 89 | `sys_chown` | `int sys_chown(const char *path, uid_t uid, gid_t gid)` | Change file owner |
| 90 | `sys_truncate` | `int sys_truncate(const char *path, off_t length)` | Truncate file to `length` |
| 91 | `sys_ftruncate` | `int sys_ftruncate(int fd, off_t length)` | Truncate by descriptor |
| 92 | `sys_select` | `int sys_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *timeout)` | Wait for descriptors |
| 93 | `sys_ppoll` | `int sys_ppoll(struct pollfd *fds, nfds_t n, const struct timespec *timeout, const sigset_t *mask)` | `sys_poll` with a signal mask |
| 94 | `sys_epoll_create1` | `int sys_epoll_create1(int flags)` | Create an epoll set |
| 95 | `sys_epoll_ctl` | `int sys_epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev)` | Change an epoll set |
| 96 | `sys_epoll_wait` | `int sys_epoll_wait(int epfd, struct epoll_event *ev, int max, int timeout_ms)` | Wait for an epoll set |
| 97 | `sys_fchmod` | `int sys_fchmod(int fd, mode_t mode)` | Change permissions by descriptor |
| 98 | `sys_fchown` | `int sys_fchown(int fd, uid_t uid, gid_t gid)` | Change owner by descriptor |
| 99 | `sys_fchdir` | `int sys_fchdir(int fd)` | Change the working directory to an open one |
| 100 | `sys_fstatat` | `int sys_fstatat(int dirfd, const char *path, struct stat *buf, int flags)` | `sys_stat` relative to `dirfd` |
| 101 | `sys_openat` | `int sys_openat(int dirfd, const char *path, int flags, mode_t mode)` | Open relative to `dirfd` |
| 102 | `sys_pread` | `ssize_t sys_pread(int fd, void *buf, size_t len, off_t offset)` | Read at offset (no f_pos change) |
| 103 | `sys_pwrite` | `ssize_t sys_pwrite(int fd, const void *buf, size_t len, off_t offset)` | Write at offset |
| 104 | `sys_readv` | `ssize_t sys_readv(int fd, const struct iovec *iov, int iovcnt)` | Scatter read |
| 105 | `sys_writev` | `ssize_t sys_writev(int fd, const struct iovec *iov, int iovcnt)` | Gather write |
| 106 | `sys_mkdirat` | `int sys_mkdirat(int dirfd, const char *path, mode_t mode)` | `sys_mkdir` relative to `dirfd` |
| 107 | `sys_unlinkat` | `int sys_unlinkat(int dirfd, const char *path, int flags)` | `sys_unlink` relative to `dirfd`, or `sys_rmdir` with `AT_REMOVEDIR` |
| 108 | `sys_renameat` | `int sys_renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath)` | `sys_rename` relative to descriptors |
| 109 | `sys_preadv` | `ssize_t sys_preadv(int fd, const struct iovec *iov, int iovcnt, off_t offset)` | Scatter read at an offset |
| 110 | `sys_pwritev` | `ssize_t sys_pwritev(int fd, const struct iovec *iov, int iovcnt, off_t offset)` | Gather write at an offset |
| 111 | `sys_fsync` | `int sys_fsync(int fd)` | Flush file data and metadata to disk; `EINVAL` if `fd` is not a file |
| 112 | `sys_fdatasync` | `int sys_fdatasync(int fd)` | As `sys_fsync`; may leave out metadata that reading the data does not need |
| 113 | `sys_sync` | `void sys_sync(void)` | Flush every mounted filesystem |
| 114 | `sys_epoll_pwait` | `int sys_epoll_pwait(int epfd, struct epoll_event *ev, int max, int timeout_ms, const sigset_t *mask)` | `sys_epoll_wait` with a signal mask |
| 115 | `sys_pselect` | `int sys_pselect(int n, fd_set *r, fd_set *w, fd_set *e, const struct timespec *timeout, const sigset_t *mask)` | `sys_select` with a signal mask |
| 116 | `sys_utimensat` | `int sys_utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)` | Set the access and modification time |
| 117 | `sys_fallocate` | `int sys_fallocate(int fd, int mode, off_t offset, off_t length)` | Reserve, zero or give back storage |
| 118 | `sys_copy_file_range` | `ssize_t sys_copy_file_range(int in, off_t *in_offset, int out, off_t *out_offset, size_t count, unsigned flags)` | Copy between regular files |
| 119 | `sys_sendfile` | `ssize_t sys_sendfile(int out, int in, off_t *offset, size_t count)` | Copy from a regular file to any descriptor |
| 120 | `sys_statfs` | `int sys_statfs(const char *path, struct statfs *buf)` | Size, free space and flags of the filesystem that `path` is on |
| 121 | `sys_fstatfs` | `int sys_fstatfs(int fd, struct statfs *buf)` | The same by descriptor |
| 122 | `sys_mount` | `int sys_mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data)` | Mount, bind, move or remount. See [mount-system.md](../filesystem/mount-system.md) |
| 123 | `sys_umount2` | `int sys_umount2(const char *target, int flags)` | Unmount |
| 124 | `sys_umask` | `mode_t sys_umask(mode_t mask)` | Permissions that new files do not get. Returns the mask of before |
| 125 | `sys_faccessat` | `int sys_faccessat(int dirfd, const char *path, int mode, int flags)` | `sys_access` relative to `dirfd`; with `AT_EACCESS` for the effective user |
| 126 | `sys_fchmodat` | `int sys_fchmodat(int dirfd, const char *path, mode_t mode, int flags)` | `sys_chmod` relative to `dirfd`. There are no flags |
| 127 | `sys_fchownat` | `int sys_fchownat(int dirfd, const char *path, uid_t uid, gid_t gid, int flags)` | `sys_chown` relative to `dirfd`; with `AT_SYMLINK_NOFOLLOW` of a link itself |
| 232 | `sys_mknodat` | `int sys_mknodat(int dirfd, const char *path, mode_t mode, dev_t dev)` | Make a pipe with a name, a socket, a regular file, or (root only) a device. The type is in `mode` |

## `sys_open` Flags

| Flag | Effect |
|---|---|
| `O_RDONLY` / `O_WRONLY` / `O_RDWR` | Open mode |
| `O_CREAT` | Create if not exists (requires `mode`) |
| `O_EXCL` | With `O_CREAT`: fail if exists |
| `O_TRUNC` | Truncate to zero on open |
| `O_NOCTTY` | Do not make a terminal the controlling one |
| `O_APPEND` | All writes go to end of file |
| `O_NONBLOCK` | Non-blocking I/O |
| `O_CLOEXEC` | Set close-on-exec flag |
| `O_SYNC` | Each write is synced to disk before returning |
| `O_DIRECTORY` | Fail if not a directory |

## `sys_fcntl` Commands

| `cmd` | Description |
|---|---|
| `F_DUPFD` | Duplicate fd to next available ≥ arg |
| `F_GETFD` / `F_SETFD` | Get/set `FD_CLOEXEC` flag |
| `F_GETFL` / `F_SETFL` | Get the file status flags; change `O_NONBLOCK` and `O_APPEND` |
| `F_GETLK` / `F_SETLK` / `F_SETLKW` | POSIX advisory file locking |

## File Times

Every file has an access time, a modification time and a change time, in nanoseconds.
Files on disk keep them, up to the year 2106.

| Time | Changes when |
|---|---|
| `atime` | The file is read, but only if `atime` is not later than `mtime` or `ctime`, or is a day old. This keeps reads from causing a write each time |
| `mtime` | The contents change, or the names in a directory |
| `ctime` | `mtime` changes by a write, or the mode, owner, times, name or number of links change. It cannot be set |

`sys_utimensat` takes the new `atime` and `mtime`, or `NULL` for the current time. A
`tv_nsec` of `UTIME_NOW` means the current time and `UTIME_OMIT` leaves that time alone.
`AT_SYMLINK_NOFOLLOW` changes a symbolic link itself. Without a path, the call is about
the file `dirfd`, which is how `futimens` works.

## `sys_fallocate` Modes

| `mode` | Effect |
|---|---|
| `0` | Reserve storage for the range. The file gets longer if the range ends past it |
| `FALLOC_FL_KEEP_SIZE` | The same, without changing the size |
| `FALLOC_FL_ZERO_RANGE` | Zero the range and reserve storage for it. Can be combined with `FALLOC_FL_KEEP_SIZE` |
| `FALLOC_FL_PUNCH_HOLE \| FALLOC_FL_KEEP_SIZE` | Zero the range and give back every whole block in it |

Other modes fail with `EOPNOTSUPP`. New storage always reads as zero. On ext4 and FrFS, a write to
reserved storage cannot fail with `ENOSPC`. A hole in a
ramfs file takes no memory.

## Copying Inside the Kernel

`sys_copy_file_range` and `sys_sendfile` copy without passing the data through the
program. With a pointer to an offset, the call starts there, updates it, and leaves the
position of the descriptor alone; with `NULL` it uses the position.

- Both return the number of bytes copied, which can be less than asked for, and 0 at the
  end of the input.
- What could not be written counts as not read.
- `sys_copy_file_range` needs two regular files, which may be on different filesystems.
  Ranges of one file must not overlap (`EINVAL`), and the output must not be open with
  `O_APPEND` (`EBADF`).
- `sys_sendfile` needs a regular file as input. The output can be anything that can be
  written to, such as a pipe or a terminal.

## Common Error Returns

| Errno | Meaning |
|---|---|
| `ENOENT` | Path component does not exist |
| `ENAMETOOLONG` | The path has more than 4095 bytes, or a component more than 255 |
| `EACCES` | Permission denied |
| `EEXIST` | File already exists (`O_CREAT | O_EXCL`) |
| `EISDIR` | Is a directory (cannot open directory with `O_WRONLY`) |
| `ENOTDIR` | Path component is not a directory |
| `EBADF` | Invalid fd |
| `EMFILE` | Per-process fd limit reached |
| `ENFILE` | System-wide fd limit reached |
| `ENOSPC` | No space left on device |
| `EIO` | I/O error (disk failure) |

## Related Documents

- [overview.md](overview.md)
- [dispatch-path.md](dispatch-path.md)
- [filesystem/vfs-api.md](../filesystem/vfs-api.md)
- [ipc/fd-abstraction.md](../ipc/fd-abstraction.md)
