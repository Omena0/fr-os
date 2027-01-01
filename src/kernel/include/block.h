/*
 * block.h - block devices.
 *
 * A block device is a number of 512-byte sectors with a synchronous read and write.
 * Drivers register one here, and it appears in /dev. What is on it is either a mounted
 * filesystem or is written through /dev, never both.
 */
#ifndef BLOCK_H
#define BLOCK_H

#include <list.h>
#include <types.h>

struct vfs_super;
struct devfs_node;
struct module;

#define BLOCK_SECTOR_SIZE 512
#define BLOCK_MAX_DEVICES 16

/* The operations return 0 or a negative errno, and get a range that exists, of whole blocks
 * if the blocks of the disk are larger. */
struct block_device {
    struct module *owner;       /* THIS_MODULE, which stays while the disk is in use */
    const char *name;           /* or NULL: then `prefix` and the first free letter */
    const char *prefix;
    u64 sectors;
    int (*read)(struct block_device *dev, u64 lba, u32 count, void *buf);
    int (*write)(struct block_device *dev, u64 lba, u32 count,
                 const void *buf);              /* NULL if it is read-only */
    int (*flush)(struct block_device *dev);     /* NULL without a write cache */
    /* Called when nobody uses it any more after block_unregister(), and frees it. Only for a
     * disk that can be pulled out while it is in use. */
    void (*release)(struct block_device *dev);
    void *private;
    u8 block_shift;             /* a block has this many sectors, as a power of 2 */
    u8 alignment;               /* of memory for read and write, or 0 if any will do */

    /* Not for the driver. */
    struct vfs_super *super;    /* of the filesystem that is mounted, or NULL */
    u32 writers;                /* how often it is open for writing in /dev */
    u32 users;
    bool gone, unregistered;
    char made_name[24];
    struct list_head partitions;        /* of a disk, or the place in that list */
    struct block_device *disk;          /* that this is a partition of, or NULL */
    unsigned number;                    /* of the partition, from 1 */
    u64 first;                          /* sector of the disk */
    struct devfs_node *node;
};

/* Add a device, which has to stay valid, also to /dev. */
int block_register(struct block_device *dev);
/* Let nobody use it from now on: everything is an error, and no operation runs any more. */
void block_disconnect(struct block_device *dev);
/* The same, and forget it. Without `release` nobody may use it, which is so when its module is
 * removed. */
void block_unregister(struct block_device *dev);

/* Keep a device from being freed, and its module from being removed. Returns false if it is
 * gone. */
bool block_get(struct block_device *dev);
void block_put(struct block_device *dev);

/* Disks have an index below this. Partitions have none. */
int block_device_count(void);
struct block_device *block_device_at(int index);        /* or NULL */

/* The number that stat(2) reports, and the device that has it, or NULL. */
u32 block_device_number(const struct block_device *dev);
struct block_device *block_device_find(u32 number);

/* A device by its name, with or without /dev/, or NULL. */
struct block_device *block_device_named(const char *name);

/* Whether a filesystem that can write is on the device, or one that shares sectors with it:
 * the disk of a partition, or a partition of the disk. */
bool block_is_mounted(const struct block_device *dev);
/* The same for somebody who has it open for writing in /dev. */
bool block_is_written(const struct block_device *dev);

/* For block.c. Under vfs_lock(). */
int block_add_node(struct block_device *dev);           /* to /dev */
void block_add_partitions(struct block_device *disk);
void block_disconnect_partitions(struct block_device *disk);
void block_free_partitions(struct block_device *disk);

/* Read or write whole sectors. `buf` is any kernel memory. Both return 0 or a negative
 * errno. */
int block_read(struct block_device *dev, u64 lba, u32 count, void *buf);
int block_write(struct block_device *dev, u64 lba, u32 count, const void *buf);

/* Make every completed write durable. A write alone only reaches the drive's
 * cache; reads see it either way. Returns 0 or a negative errno. */
int block_flush(struct block_device *dev);

#endif
