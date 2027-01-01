# Sharing Directories with the Host

While Fr OS runs in QEMU, it can use directories of the host. Both sides see the changes of
the other at once. This is for looking into a running system, and for trying a new build
of a program without a new image and a reboot.

## Use

- **`/host`** is the directory `host/` next to `run.sh`. `HOST_DIR=path ./run.sh` shares
  another one, and `HOST_DIR= ./run.sh` none. For example, compile a program to
  `host/prog` and type `/host/prog` in the guest. Do that again after each build.
- **The whole root filesystem** can be a directory: `FS_BUS=9p ./run.sh` uses
  `filesystem/`, or what `FS_DIR` names. There is no disk then. `make` installs programs in
  `filesystem/bin/`, and the running system has them at once. What the guest writes ends
  up there too, so use a copy if you do not want that.

Files that the guest makes belong to the user who runs QEMU. `chown` only works if that is
root, and there is no `fallocate`. Symbolic links are followed by the guest, so an absolute
one leads to a file of the guest.

## How It Works

QEMU has a server for the protocol 9P (`-virtfs`), so there is no program of ours on the
host. The client in the kernel speaks the variant `9P2000.L`, over virtio:

| File | Subject |
|---|---|
| `src/kernel/drivers/virtio/virtio_9p.c` | Finds the devices and carries messages. Each server has a tag |
| `src/kernel/include/p9_channel.h` | Between that and the client, so that there can be other transports |
| `src/kernel/fs/9p/client.c` | The messages |
| `src/kernel/fs/9p/super.c`, `inode.c`, `file.c` | The filesystem |

At boot the server with the tag `root` becomes `/`, in place of a disk. Each other one is
mounted at `/` and its tag, in a directory that is made if it does not exist.

## Keeping Up with the Other Side

The server does not tell when something changes. So the superblock has the flag
`VFS_SHARED`, which changes what the VFS does:

- Each name of a path is looked up on the server every time. If it is another file than
  before, the old dentry and everything below it leave the cache. Programs that have those
  files open keep them.
- A dentry leaves the cache with its last user, and its inode with it.
- `inode_ops.refresh` reads the attributes again for `stat`, `lseek` to the end and
  `O_APPEND`.
- `inode_ops.prepare` opens the file on the server when a program opens it. So an error shows
  up there, and the file stays readable after its name is gone.
- `read` and `write` always ask the server. Only `mmap` keeps contents in the page cache, and
  each new mapping reads them again. Mappings can be private, or shared and only read.

That makes each operation a few round trips to the host. It is meant for
development; a disk is faster.

Two things can go wrong, as with other clients of 9P. If the host deletes a file that the
guest has open and the new one gets the same inode number, the guest takes them for one
file. And the clocks can differ a little, so a file can have a time in the near future.

## Tests

`make host-share` runs `tests/host_share.py`: changes from both sides at the shell prompt,
and random operations on a root filesystem that is a directory. It is part of
`make check`.

## Related Documents

- [overview.md](overview.md)
- [vfs-layer.md](vfs-layer.md)
- [run-script.md](../build/run-script.md)
