# Mount System

All files are in one tree with the root `/`. A filesystem becomes part of the tree when it
is mounted at a directory, and a directory can be shown at a second place. This is in
`src/kernel/fs/vfs/mount.c`; the structures are in `src/kernel/include/vfs.h`.

## Using It

```
mount /dev/vdb /mnt                  a disk, with ext4 or FrFS
mount -r /dev/vdb /mnt               only for reading
mount -t ramfs none /mnt             an empty filesystem in memory
mount -t 9p host /mnt                a directory of the host, by its tag
mount -o bind /home/data /mnt        a directory at a second place
mount -o move /mnt /srv              move it, with all that is mounted below it
mount -o remount,ro /mnt             change how it can be used
umount /mnt
df -h /mnt                           how full it is
```

Disks are in `/dev`: `vda`, `vdb` and so on for virtio, `nvme0n1` for NVMe, `sda` for SATA, and `hda` for IDE.
`DISKS=disk.img ./run.sh` attaches another one. Mounting and unmounting needs user 0.

## Structures

| Structure | One for each | Goes when |
|---|---|---|
| `struct fs_type` | Kind of filesystem. A driver registers it with `vfs_register_type()` | Never |
| `struct vfs_super` | Filesystem that is in use | Its last mount goes. The VFS calls `stop`, which writes everything, and then `release` |
| `struct vfs_mount` | Place where a filesystem, or a directory of it, is seen | It is unmounted, and nobody uses it any more |

The same directory can be seen in several mounts, and what is above it and what is allowed
depends on which. So a place is a `struct vfs_path`, a mount **and** a dentry: open files,
working directories and all VFS functions use it. A path holds a reference to both.

`mnt_on` is the path a mount is at. All mounts are in the list `vfs_mounts`, each after the
one it is on. Path lookup looks for a mount only at a dentry with `DCACHE_MOUNTED`. `..` at
the root of a mount goes on from `mnt_on`.

## `mount`

```c
int mount(const char *source, const char *target, const char *fstype,
          unsigned long flags, const void *data);
```

The flags say which of these it is:

| Flag | What happens |
|---|---|
| none of these | A new mount of the filesystem that `fstype` makes of `source` |
| `MS_BIND` | `source`, a file or a directory, is at `target` too. With `MS_REC`, so is what is mounted below it |
| `MS_MOVE` | The mount at `source` is at `target` instead. `ELOOP` if that is inside of it |
| `MS_REMOUNT` | The mount at `target` gets new flags. `MS_RDONLY` applies to the whole filesystem, or with `MS_BIND` only to this place |
| `MS_PRIVATE` | Nothing, because every mount is private. Shared and slave mounts do not exist |

What `source` means is up to the driver. For ext4 and FrFS it is a block device, and the VFS
opens it. If the device is mounted already, the new mount shares the superblock; `EBUSY` if
one is read-only and the other is not. A target can have something mounted on it already,
which is then hidden.

These flags belong to the place, except for `MS_RDONLY` as said above:

| Flag | Effect |
|---|---|
| `MS_RDONLY` | Changes are `EROFS` |
| `MS_NODEV` | Opening a device is `EACCES` |
| `MS_NOEXEC` | Running a program is `EACCES` |
| `MS_SYNCHRONOUS` | `write` returns when the data is on the disk |
| `MS_NOATIME`, `MS_NODIRATIME` | Reading does not change the access time, of anything or of directories |
| `MS_RELATIME`, `MS_STRICTATIME` | It changes only if it is older than the last change or a day, which is the default, or always |
| `MS_NOSUID` | Kept and reported. There are no set-user-ID programs yet |

## `umount`

`umount` is `EBUSY` while there are open files, working directories or other mounts in the
mount. `MNT_DETACH` takes it out of the tree at once, with what is mounted on it, and ends
it with its last user. `/` cannot be unmounted. When `umount` has ended the last mount of a
disk, there is nothing left to write or to recover.

## Disks as Files

A disk in `/dev` can be read, and written if no filesystem on it is mounted for writing
(`EBUSY`). A disk that is open for writing cannot be mounted. Nothing is cached. `ioctl`
has `BLKGETSIZE64`, `BLKSSZGET`, `BLKROGET` and `BLKFLSBUF` (`uapi/blkdev.h`).

## At Boot

| Mount | What |
|---|---|
| `/` | The first disk with a filesystem, or the 9P share `root` |
| `/tmp` | ramfs |
| `/dev` | devfs, `src/kernel/fs/devfs.c`. A driver adds a node with `devfs_add()`, and opening it gives a file with the operations of the driver. Programs cannot create or remove anything there |
| `/host` | The [directory of the host](host-share.md), if there is one |

**Planned:** `/sys`, `pivot_root`, shared and slave mounts, a mount namespace
for each group of processes, and `root=` on the kernel command line.

## Tests

`tests/runtime/kernel/test_mount.c` has the calls and their errors. `make mount-disks`
mounts more disks at the shell prompt, and checks them on the host after `umount`.

## Related Documents

- [vfs-layer.md](vfs-layer.md)
- [vfs-api.md](vfs-api.md)
- [ipc/namespace-isolation.md](../ipc/namespace-isolation.md)
- [security/namespaces.md](../security/namespaces.md)
