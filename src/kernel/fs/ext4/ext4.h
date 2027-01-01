/*
 * ext4.h - inside of the ext4 driver. docs/src/filesystem/ext4-overview.md has the
 * design.
 *
 *   super.c    mounting, the superblock, recovery of an unclean volume
 *   journal.c  transactions, writing them to the log, replaying the log
 *   alloc.c    block and inode bitmaps, group descriptors
 *   extents.c  the tree that maps the blocks of a file to those of the volume
 *   inode.c    inodes in memory and on the disk, the orphan list
 *   file.c     reading and writing, truncate, fallocate
 *   dir.c      directory blocks and the operations on names
 *   htree.c    the hash tree of large directories
 *
 * Everything runs under vfs_lock(), so there is one operation at a time.
 *
 * An operation that changes metadata does it between ext4_begin() and ext4_end().
 * It changes a buffer and then calls ext4_dirty(); all changes of an operation get
 * to the disk together or not at all. Operations are collected in one running
 * transaction. Something that can touch any number of blocks, such as removing a
 * large file, is done in several operations, after each of which the volume is
 * consistent.
 */
#ifndef EXT4_H
#define EXT4_H

#include <block.h>
#include <buffer.h>
#include <crc.h>
#include <kstring.h>
#include <ktime.h>
#include <list.h>
#include <types.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>
#include "disk.h"

/* The most blocks one operation changes: a rename that splits nodes in two
 * directories stays well below. */
#define EXT4_OP_BLOCKS 64u

#define EXT4_INODE_BUCKETS 1024u

struct ext4_journal;

struct ext4_group {
    struct ext4_group_desc *desc;       /* in a buffer that stays held */
    struct buffer *desc_buf;
    u8 *freed;                  /* freed since the last commit, or NULL */
    bool bitmaps_changed;       /* their checksums are out of date */
};

struct ext4_volume {
    struct vfs_super *sb;
    struct block_device *dev;
    struct buffer_cache cache;
    struct ext4_journal *journal;       /* NULL without one */

    struct buffer *super_buf;
    struct ext4_super *super;           /* in there */

    u32 block_size;
    u32 block_bits;
    u64 blocks;
    u32 first_block;            /* of group 0 */
    u32 blocks_per_group;
    u32 inodes_per_group;
    u32 inodes;
    u32 first_ino;              /* lower ones are for the filesystem itself */
    u32 inode_size;
    u16 extra_isize;            /* for new inodes */
    u32 desc_size;
    u32 table_blocks;           /* of one group's inode table */
    u32 group_count;
    struct ext4_group *groups;

    bool csum;                  /* METADATA_CSUM */
    bool dir_index;
    u32 csum_seed;
    u8 hash_version;            /* for new hash trees */

    u64 free_blocks;
    u32 free_inodes;
    u64 freed_blocks;           /* of them, not to be used before a commit */
    u64 reserved_blocks;        /* see ext4_alloc_blocks() */

    struct list_head orphans;   /* ext4_inode.orphan, newest first */
    struct list_head inode_hash[EXT4_INODE_BUCKETS];
    struct ext4_listing *listing;       /* see htree.c */
    bool writable;              /* the device and the features allow changes */
    bool failed;                /* no more changes: see ext4_fail() */
};

/* The part of an inode that struct vfs_inode has no field for. */
struct ext4_inode {
    struct vfs_inode *vfs;
    struct list_head hash;
    struct list_head orphan;    /* on ext4_volume.orphans */
    u32 next_orphan;            /* the one before it, as on the disk */
    u32 flags;
    u32 generation;
    u32 csum_seed;
    u64 xattr_block;
    u64 crtime;
    bool fresh;                 /* not written yet */
    u32 version;                /* changes with the names in a directory */
    union {
        u32 block[EXT4_N_BLOCKS];
        struct ext4_extent_header extents;
        char link[EXT4_N_BLOCKS * 4];   /* a short symbolic link */
    };
};

static inline struct ext4_volume *ext4_vol(const struct vfs_inode *in)
{
    return in->i_sb->s_private;
}

static inline struct ext4_inode *ext4_i(const struct vfs_inode *in)
{
    return in->i_private;
}

static inline bool ext4_is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

static inline u64 ext4_join(u32 lo, u32 hi)
{
    return lo | (u64)hi << 32;
}

/* ------------------------------------------------------------- journal.c --- */

/* Find the journal, and replay what a crash left in it. Returns 1 if it did, and
 * then nothing that was read from the volume before is right any more. */
int ext4_journal_open(struct ext4_volume *vol);
void ext4_journal_close(struct ext4_volume *vol);

/* ext4_end() returns `rc`, or an error of its own if that is 0. */
int ext4_begin(struct ext4_volume *vol);
int ext4_end(struct ext4_volume *vol, int rc);

/* This buffer of metadata has changed, or is about to. */
void ext4_dirty(struct ext4_volume *vol, struct buffer *b);

/* Blocks of metadata were freed: an old copy in the log must not come back. */
void ext4_revoke(struct ext4_volume *vol, u64 block, u32 count);

/* Make everything durable. With `clean`, leave nothing to recover. */
int ext4_commit(struct ext4_volume *vol);
int ext4_checkpoint(struct ext4_volume *vol, bool clean);

/* The volume is corrupt or the disk does not work. Refuse every later change,
 * and throw away the ones that are not committed. Returns `rc`. */
int ext4_fail(struct ext4_volume *vol, int rc, const char *what, u64 where);

/* --------------------------------------------------------------- super.c --- */

/* Fill in the free counts and the checksum, before a commit. */
void ext4_seal_super(struct ext4_volume *vol);

/* --------------------------------------------------------------- alloc.c --- */

int ext4_groups_open(struct ext4_volume *vol);
void ext4_groups_close(struct ext4_volume *vol);

/*
 * Allocate up to `want` neighbouring blocks for `in`, close to `goal` (0 for
 * anywhere that suits the inode). *got is at least 1. `reserve` allows the use of
 * the last blocks of the volume. They are for extent trees, so that it is always
 * possible to note where data is.
 */
int ext4_alloc_blocks(struct vfs_inode *in, u64 goal, u32 want, bool reserve,
                      u64 *block, u32 *got);
/* `metadata` says whether they had that in them, or file data. */
int ext4_free_blocks(struct vfs_inode *in, u64 block, u32 count, bool metadata);

int ext4_alloc_ino(struct ext4_volume *vol, const struct vfs_inode *dir,
                   bool is_dir, u32 *ino);
int ext4_free_ino(struct ext4_volume *vol, u32 ino, bool is_dir);

/* Where an inode is on the disk. */
int ext4_inode_place(struct ext4_volume *vol, u32 ino, u64 *block, u32 *offset);

/* Before and after a commit: the checksums, and the blocks freed in it. */
int ext4_seal_groups(struct ext4_volume *vol);
void ext4_release_freed(struct ext4_volume *vol);

/* ------------------------------------------------------------- extents.c --- */

struct ext4_map {
    u64 block;                  /* 0 = a hole */
    u32 count;                  /* file blocks for which this is the answer */
    bool unwritten;             /* reserved; reads as zeroes */
};

#define EXT4_MAX_FILE_BLOCKS 0xFFFFFFFFu

void ext4_extents_init(struct vfs_inode *in);
int ext4_map(struct vfs_inode *in, u32 index, struct ext4_map *map);

/* Map `count` file blocks that are a hole. */
int ext4_extent_add(struct vfs_inode *in, u32 index, u64 block, u32 count,
                    bool unwritten);

/* Change whether blocks that are mapped count as written. They are neighbours. */
int ext4_extent_mark(struct vfs_inode *in, u32 index, u64 block, u32 count,
                     bool unwritten);

/* Free what is mapped first in [from, end), one extent at most, and set *next
 * to where to go on, or to `end`. Call it again in the next operation. */
int ext4_extent_remove(struct vfs_inode *in, u32 from, u32 end, u32 *next);

/* --------------------------------------------------------------- inode.c --- */

int ext4_iget(struct vfs_super *sb, u32 ino, struct vfs_inode **out);
int ext4_new_inode(struct vfs_inode *dir, u32 mode, struct vfs_inode **out);
int ext4_store(struct vfs_inode *in);           /* inside an operation */
int ext4_store_inode(struct vfs_inode *in, u32 changed);        /* as an operation */
void ext4_iput(struct vfs_inode *in);

/* An inode on the orphan list is truncated to its size, or released if it has no
 * name, when the volume is mounted after a crash. */
int ext4_orphan_add(struct vfs_inode *in);
int ext4_orphan_remove(struct vfs_inode *in);
int ext4_orphans_recover(struct ext4_volume *vol);

/* ---------------------------------------------------------------- file.c --- */

ssize_t ext4_write_data(struct vfs_inode *in, u64 off, const void *buf, size_t len);

/* Free all blocks from `first` on. */
int ext4_free_from(struct vfs_inode *in, u32 first);

ssize_t ext4_read(struct vfs_inode *in, u64 off, void *buf, size_t len);
ssize_t ext4_write(struct vfs_inode *in, u64 off, const void *buf, size_t len);
int ext4_read_pages(struct vfs_inode *in, struct cached_page **pages, u32 count);
int ext4_write_pages(struct vfs_inode *in, struct cached_page **pages, u32 count);
int ext4_make_writable(struct vfs_inode *in, struct cached_page *page);
int ext4_truncate(struct vfs_inode *in, u64 size);
int ext4_fallocate(struct vfs_inode *in, u32 mode, u64 off, u64 len);
int ext4_fsync(struct vfs_inode *in);

/* ----------------------------------------------------------------- dir.c --- */

/* The bytes of a directory block that are for records. */
u32 ext4_dir_space(const struct ext4_volume *vol);
u32 ext4_dirent_size(size_t name_len);

/* The record at `off`, or NULL if it cannot be one. */
struct ext4_dirent *ext4_dirent_at(const struct ext4_volume *vol, u8 *data, u32 off);

/* One block of a directory, with its checksum checked. */
int ext4_dir_read(struct vfs_inode *dir, u32 index, struct buffer **out);

/* Add a block to a directory. It is empty, and dirty. */
int ext4_dir_append(struct vfs_inode *dir, u32 *index, struct buffer **out);

/* Set the checksum of a block of records, and write it. */
void ext4_dir_store(struct vfs_inode *dir, struct buffer *b);

/* Make the whole block one record, unused. */
void ext4_dir_clear(const struct ext4_volume *vol, u8 *data);

/* Find a record in one block. Returns -ENOENT if it is not there. */
int ext4_block_find(const struct ext4_volume *vol, u8 *data, const char *name,
                    size_t len, struct ext4_dirent **de, struct ext4_dirent **prev);

/* Put a record in one block. Returns -ENOSPC if it does not fit. */
int ext4_block_add(const struct ext4_volume *vol, u8 *data, const char *name,
                   size_t len, u32 ino, u8 type);

/* Give one record to readdir. */
int ext4_dirent_report(const struct ext4_dirent *de, s64 next,
                       struct kdirent *out, size_t cap);

extern const struct inode_ops ext4_inode_ops;

/* --------------------------------------------------------------- htree.c --- */

/* Whether the directory has a hash tree that this driver can use. */
bool ext4_has_tree(struct vfs_inode *dir);

/* Whether readdir goes in the order of the hashes, which stays the same when a
 * directory grows. */
bool ext4_lists_by_hash(struct vfs_inode *dir);

/* Find the block with a name. The caller releases *b. */
int ext4_tree_find(struct vfs_inode *dir, const char *name, size_t len,
                   struct buffer **b, struct ext4_dirent **de,
                   struct ext4_dirent **prev);
int ext4_tree_add(struct vfs_inode *dir, const char *name, size_t len, u32 ino,
                  u8 type);

/* Set the checksum of the root or a node of a tree, and write it. */
void ext4_tree_store(struct vfs_inode *dir, struct buffer *b);

/* Turn a directory of one full block into a hash tree. */
int ext4_tree_create(struct vfs_inode *dir);

int ext4_tree_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                      size_t cap);
void ext4_listing_free(struct ext4_volume *vol);

#endif
