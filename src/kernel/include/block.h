/*
 * block.h - block devices.
 *
 * A block device is a number of 512-byte sectors with a synchronous read and write.
 * Drivers register one here; a filesystem finds its own by looking at the contents.
 */
#ifndef BLOCK_H
#define BLOCK_H

#include <types.h>

#define BLOCK_SECTOR_SIZE 512
#define BLOCK_MAX_DEVICES 16

/* The operations return 0 or a negative errno, and get a range that exists. */
struct block_device {
    const char *name;
    u64 sectors;
    int (*read)(struct block_device *dev, u64 lba, u32 count, void *buf);
    int (*write)(struct block_device *dev, u64 lba, u32 count,
                 const void *buf);              /* NULL if it is read-only */
    int (*flush)(struct block_device *dev);     /* NULL without a write cache */
    void *private;
};

/* Add a device, which has to stay valid. Only during boot. */
int block_register(struct block_device *dev);

int block_device_count(void);
struct block_device *block_device_at(int index);

/* Read or write whole sectors. `buf` is any kernel memory. Both return 0 or a negative
 * errno. */
int block_read(struct block_device *dev, u64 lba, u32 count, void *buf);
int block_write(struct block_device *dev, u64 lba, u32 count, const void *buf);

/* Make every completed write durable. A write alone only reaches the drive's
 * cache; reads see it either way. Returns 0 or a negative errno. */
int block_flush(struct block_device *dev);

#endif
