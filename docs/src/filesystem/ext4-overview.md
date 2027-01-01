# ext4 Overview

## Design

ext4 is the filesystem of the root partition and of all data volumes. The driver is in
`src/kernel/fs/ext4/`, reads and writes volumes that `mkfs.ext4` makes with its default
options, and leaves them in a state that Linux and `e2fsck` accept.

| File | Subject |
|---|---|
| `disk.h` | The structures on the disk |
| `super.c` | Mounting, and stopping before the machine is turned off |
| `journal.c` | Transactions, the log and its recovery. See [ext4-journaling.md](ext4-journaling.md) |
| `alloc.c` | Block groups: which blocks and inodes are in use |
| `inode.c` | Inodes in memory and on the disk, and files that have to be deleted after a crash |
| `extents.c` | Where the blocks of a file are. See [ext4-extents.md](ext4-extents.md) |
| `file.c` | Reading, writing, truncating and `fallocate` |
| `dir.c`, `htree.c` | Directories, and the hash tree of large ones |

File data is in the [page cache](page-cache.md). Metadata goes through the block cache in
`src/kernel/fs/buffer.c`, which takes at most 1/32 of the memory (128 MiB). Both write
neighbouring blocks with one request.

## Supported Features

| Feature | Status | Notes |
|---|---|---|
| Journal (`has_journal`) | Yes | Metadata, in the order of `data=ordered`. Volumes without a journal work too |
| Extents (`extent`) | Yes | Needed. A file with the older indirect blocks cannot be read: `EOPNOTSUPP` |
| Holes and unwritten extents | Yes | `fallocate` reserves storage without writing zeroes |
| Hash trees (`dir_index`, `dir_nlink`) | Yes | Two levels, also splitting and making new trees |
| Checksums (`metadata_csum`, `uninit_bg`) | Yes | Checked when read, for all metadata and the journal. CRC32C with the SSE4.2 instruction where there is one |
| Large files and volumes (`64bit`, `huge_file`, `large_file`) | Yes | |
| `flex_bg`, `sparse_super`, `extra_isize` | Yes | |
| `orphan_file` | Recovery | Files listed there are deleted at mount; new ones go on the older list |
| Times with nanoseconds | Yes | Needs inodes of more than 128 bytes |
| Extended attributes | Kept | They are not lost or leaked, but there are no system calls for them yet |
| Delayed allocation | No | A block is chosen when it is written |
| `inline_data`, `encrypt`, `casefold`, `bigalloc`, `meta_bg` | No | Such a volume is not mounted |

A feature that is unknown but allows reading makes the mount read-only. So does a volume
that is marked as having errors, and the driver marks one itself when it finds a
contradiction. A read-only disk whose journal needs recovery is not mounted.

## On-Disk Layout

```
Block 0:           Boot sector (unused), and the superblock at byte 1024
Block 1:           Group descriptor table
Block groups:
  Each group contains:
    - Group descriptor (in the descriptor table)
    - Block bitmap (tracks free/used blocks in this group)
    - Inode bitmap (tracks free/used inodes in this group)
    - Inode table (array of struct ext4_inode)
    - Data blocks
```

The superblock is the authoritative source for filesystem parameters: block size, inode count, block count, journal inode number, feature flags, and UUID.

## Block and Inode Sizes

- Block size: 1, 2 or 4 KiB, which `mkfs.ext4 -b` chooses. The build uses 4 KiB.
- Inode size: 128 bytes or more; 256 is the default.

## Inode Structure

```c
struct ext4_inode {
    uint16_t i_mode;         // file type and permissions
    uint16_t i_uid;          // lower 16 bits of owner UID
    uint32_t i_size_lo;      // lower 32 bits of file size
    uint32_t i_atime, i_ctime, i_mtime, i_dtime; // timestamps
    uint16_t i_gid;
    uint16_t i_links_count;
    uint32_t i_blocks_lo;    // lower 32 bits of block count
    uint32_t i_flags;        // EXT4_EXTENTS_FL, etc.
    uint32_t i_block[15];    // extent tree root (when EXT4_EXTENTS_FL) or direct/indirect blocks
    // ... additional fields for ext4 features
    uint32_t i_uid_high, i_gid_high;  // upper 16 bits
    uint32_t i_size_high;
};
```

## Images and Checks

- `tools/mkext4.py` packs a directory into a volume with `mkfs.ext4` and `debugfs`, which
  are in the package `e2fsprogs`. `make` uses it for `build/fs.img`. With
  `make FS_TYPE=frfs` the root filesystem is FrFS, which needs neither.
- `tools/fsck_image.py` checks a volume with `e2fsck`, after replaying its journal.
- `make fs-stress` runs random operations on volumes of several layouts and compares them
  with a model. It also kills the machine and simulates power failures, and then checks
  the volume, and that data is there for which `fsync` has returned. See
  `tests/fs_stress.py`, whose options go in `FS_STRESS_ARGS`.

## Related Documents

- [ext4-journaling.md](ext4-journaling.md)
- [ext4-extents.md](ext4-extents.md)
- [vfs-layer.md](vfs-layer.md)
- [filesystem/overview.md](overview.md)
