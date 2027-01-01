# ext4 Journaling

## Purpose

The ext4 journal (JBD2 — Journaling Block Device 2) ensures filesystem consistency after crashes. Without journaling, a crash during a metadata update (e.g., file creation involves updating the inode bitmap, the directory entry, and the inode itself) can leave the filesystem in an inconsistent state requiring a slow `fsck` scan at next boot.

With journaling, all metadata changes are written to a sequential journal first. If a crash occurs, the journal is replayed at next mount to bring the filesystem to a consistent state. This reduces recovery time from minutes to seconds.

## Journal Location

The journal is a file, inode 8 by convention. `mkfs.ext4` chooses its size from that of
the volume: 4 MiB for the root image of 64 MiB. A journal on a device of its own is not
supported.

## Order of Writes

Only metadata goes through the journal, as with `data=ordered` in Linux: the data of a file
is written before the transaction that makes it part of the file. So after a crash a file
never has the old contents of blocks that belonged to another one. `data=journal` and
`data=writeback` do not exist here.

A block that is freed is not used again before the commit, because until then a crash
brings the file back that it was part of.

## Transactions

There is one running transaction, which collects the changes of all operations.

1. An operation begins with `ext4_begin`. If the largest one (`EXT4_OP_BLOCKS`) might not fit
   into the transaction, that is committed first. Something that can change any number of
   blocks, such as deleting a large file, is done in several operations.
2. Each block of metadata is announced with `ext4_dirty`. It stays in memory and does not go
   to its place yet.
3. `ext4_commit` writes the file data, then the changed blocks to the log, and then the
   commit block. This happens every 5 seconds, for `fsync` and `sync`, and when the
   transaction is full. An operation is never cut in two.
4. A checkpoint writes the blocks to their places, when the log is nearly full or the system
   stops. Then the log starts again at its first block. It is not used as a ring, which
   is simpler and which other implementations can replay all the same.

Metadata that is freed and then used for file data gets a revoke record, so that recovery
does not write the old contents over the data.

## Journal Data Structures

```c
struct journal_header {
    uint32_t magic;        // JBD2_MAGIC = 0xC03B3998
    uint32_t blocktype;    // descriptor, commit, revoke, superblock
    uint32_t sequence;     // transaction sequence number
};

struct journal_superblock {
    struct journal_header header;
    uint32_t blocksize;
    uint32_t maxlen;       // journal length in blocks
    uint32_t first;        // first journal block
    uint32_t sequence;     // next transaction sequence to use
    uint32_t start;        // start of log
    // ...
};
```

## Recovery

The superblock has the flag `needs_recovery` while the volume is mounted for writing.
Shutting down with `SYS_shutdown` clears it. If it is set at mount:

1. Look for transactions from `start` on. Each has to have the right sequence number,
   a commit block, and right checksums. The first that does not ends the search.
2. Collect the revoke records.
3. Write the blocks of each transaction to their places, unless they are revoked later.
4. Mark the log as empty, and read the volume again.
5. Delete the files that were open without a name, and finish truncations.

This takes time in proportion to the journal, not to the volume.

## Flushing

A disk may reorder writes until it is flushed. The journal flushes:

1. before the commit block, so that it never describes blocks that are not there,
2. after it, so that `fsync` can return,
3. after a checkpoint, before the log is used again.

## Related Documents

- [ext4-overview.md](ext4-overview.md)
- [ext4-extents.md](ext4-extents.md)
- [page-cache.md](page-cache.md)
- [drivers/storage-driver.md](../drivers/storage-driver.md)
