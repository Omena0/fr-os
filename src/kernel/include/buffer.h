/*
 * buffer.h - the blocks of a volume that are in memory.
 *
 * A filesystem reads and writes its volume through one struct buffer_cache. A
 * block has at most one buffer, so everybody sees the same contents. Buffers
 * that nobody holds stay for the next reader, and the ones not used for the
 * longest time go when the cache is full.
 *
 * Changes stay in memory until buffer_write_back(). They are of two kinds,
 * because a journal has to write file data and metadata at different times.
 * A buffer that is part of a transaction is on no list of the cache: its owner
 * holds it, and gives it back with buffer_dirty() once it may be written.
 *
 * There is no lock here. Everything runs under vfs_lock().
 */
#ifndef BUFFER_H
#define BUFFER_H

#include <types.h>
#include <list.h>

struct block_device;

enum buffer_kind {
    BUFFER_DATA,
    BUFFER_META,
    BUFFER_KINDS,
};

/* struct buffer.flags */
#define BUFFER_VALID  0x01u     /* the contents have been read or set */
#define BUFFER_DIRTY  0x02u     /* on a dirty list of the cache */
#define BUFFER_OWNED  0x04u     /* part of a transaction; `owned` is the owner's */
#define BUFFER_CHECKED 0x08u    /* for the filesystem: the checksum was right */

struct buffer {
    u64 block;
    u8 *data;
    u32 refs;
    u32 flags;
    struct list_head hash;
    struct list_head lru;       /* on the cache's list while refs is 0 */
    struct list_head dirty;     /* on one of its dirty lists, or the owner's */
};

struct buffer_cache {
    struct block_device *dev;
    u32 block_size;
    u32 sectors;                /* in one block */
    u64 blocks;                 /* on the volume */
    u32 count, limit;           /* buffers there are, and may be */
    u32 buckets;
    struct list_head *hash;
    struct list_head lru;       /* least recently used first */
    struct list_head dirty[BUFFER_KINDS];
    u32 dirty_count[BUFFER_KINDS];
    u8 *staging;                /* for writing neighbours together */
};

int buffer_cache_init(struct buffer_cache *cache, struct block_device *dev,
                      u32 block_size, u64 blocks);

/* Drop everything, written or not. No buffer may be held. */
void buffer_cache_destroy(struct buffer_cache *cache);

/* Hold the buffer of `block`, reading it if it is not in memory. */
int buffer_read(struct buffer_cache *cache, u64 block, struct buffer **out);

/* The same for a block that will be written in full: it is zeroed, not read. */
int buffer_new(struct buffer_cache *cache, u64 block, struct buffer **out);

void buffer_hold(struct buffer *b);
void buffer_release(struct buffer_cache *cache, struct buffer *b);

/* Read the missing ones of some neighbouring blocks with few requests. Only a
 * hint: an error shows up in the buffer_read() of the block. */
void buffer_prefetch(struct buffer_cache *cache, u64 block, u32 count);

/* The contents have changed and have to get to the disk. */
void buffer_dirty(struct buffer_cache *cache, struct buffer *b,
                  enum buffer_kind kind);

/* Take a buffer off the dirty lists, because its contents do not matter any
 * more or because a transaction takes care of it. */
void buffer_clean(struct buffer_cache *cache, struct buffer *b,
                  enum buffer_kind kind);

/* These blocks were given back: forget what they held. */
void buffer_forget(struct buffer_cache *cache, u64 block, u32 count,
                   enum buffer_kind kind);

/* Write all dirty buffers of a kind, in the order of their place on the disk.
 * They may still be in the cache of the drive afterwards. */
int buffer_write_back(struct buffer_cache *cache, enum buffer_kind kind);

#endif
