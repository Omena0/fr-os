/*
 * block.c - the list of block devices, and the checks that are the same for all.
 */
#include <block.h>
#include <devfs.h>
#include <export.h>
#include <klog.h>
#include <vfs.h>
#include <uapi/device.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("block");

/* A disk keeps its place, because its number comes from it. Under vfs_lock(). */
static struct block_device *devices[BLOCK_MAX_DEVICES];

int block_register(struct block_device *dev)
{
    int rc = -ENOSPC;

    vfs_lock();
    for (int i = 0; i < BLOCK_MAX_DEVICES && rc == -ENOSPC; i++) {
        if (devices[i])
            continue;
        devices[i] = dev;
        rc = block_add_node(dev);
        if (rc < 0)
            devices[i] = NULL;
    }
    vfs_unlock();
    if (rc < 0) {
        klog(KLOG_ERROR, "%s: cannot add it: error %d", dev->name, -rc);
        return rc;
    }
    klog(KLOG_INFO, "%s: %llu sectors (%llu KiB)%s", dev->name,
         (unsigned long long)dev->sectors, (unsigned long long)dev->sectors / 2,
         dev->write ? "" : ", read-only");
    return 0;
}
EXPORT_SYMBOL(block_register);

void block_unregister(struct block_device *dev)
{
    vfs_lock();
    devfs_remove(dev->node);
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++)
        if (devices[i] == dev)
            devices[i] = NULL;
    vfs_unlock();
}
EXPORT_SYMBOL(block_unregister);

int block_device_count(void)
{
    return BLOCK_MAX_DEVICES;
}

struct block_device *block_device_at(int index)
{
    return index >= 0 && index < BLOCK_MAX_DEVICES ? devices[index] : NULL;
}

u32 block_device_number(const struct block_device *dev)
{
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++)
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
EXPORT_SYMBOL(block_read);

int block_write(struct block_device *dev, u64 lba, u32 count, const void *buf)
{
    if (!dev->write)
        return -EROFS;
    if (!in_range(dev, lba, count))
        return -EINVAL;
    return dev->write(dev, lba, count, buf);
}
EXPORT_SYMBOL(block_write);

int block_flush(struct block_device *dev)
{
    return dev->flush ? dev->flush(dev) : 0;
}
EXPORT_SYMBOL(block_flush);
