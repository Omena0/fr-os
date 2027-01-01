/*
 * block.c - the list of block devices, and the checks that are the same for all.
 */
#include <block.h>
#include <klog.h>
#include <uapi/device.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("block");

static struct block_device *devices[BLOCK_MAX_DEVICES];
static int device_count;

int block_register(struct block_device *dev)
{
    if (device_count == BLOCK_MAX_DEVICES) {
        klog(KLOG_ERROR, "%s: too many block devices", dev->name);
        return -ENOSPC;
    }
    devices[device_count++] = dev;
    klog(KLOG_INFO, "%s: %llu sectors (%llu KiB)%s", dev->name,
         (unsigned long long)dev->sectors, (unsigned long long)dev->sectors / 2,
         dev->write ? "" : ", read-only");
    return block_add_node(dev);
}

int block_device_count(void)
{
    return device_count;
}

struct block_device *block_device_at(int index)
{
    return index >= 0 && index < device_count ? devices[index] : NULL;
}

u32 block_device_number(const struct block_device *dev)
{
    for (int i = 0; i < device_count; i++)
        if (devices[i] == dev)
            return DEV_DISK(i);
    return 0;
}

struct block_device *block_device_find(u32 number)
{
    return DEV_MAJOR(number) == DEV_MAJOR(DEV_DISK(0))
               ? block_device_at((int)(DEV_MINOR(number) / DEV_DISK_MINORS)) : NULL;
}

static bool in_range(const struct block_device *dev, u64 lba, u32 count)
{
    return lba <= dev->sectors && count <= dev->sectors - lba;
}

int block_read(struct block_device *dev, u64 lba, u32 count, void *buf)
{
    if (!in_range(dev, lba, count))
        return -EINVAL;
    return dev->read(dev, lba, count, buf);
}

int block_write(struct block_device *dev, u64 lba, u32 count, const void *buf)
{
    if (!dev->write)
        return -EROFS;
    if (!in_range(dev, lba, count))
        return -EINVAL;
    return dev->write(dev, lba, count, buf);
}

int block_flush(struct block_device *dev)
{
    return dev->flush ? dev->flush(dev) : 0;
}
