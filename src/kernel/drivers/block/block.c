/*
 * block.c - the list of block devices, and the checks that are the same for all.
 */
#include <block.h>
#include <devfs.h>
#include <export.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <vfs.h>
#include <vmm.h>
#include <uapi/device.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("block");

/* A disk keeps its place, because its number comes from it. Under vfs_lock(). */
static struct block_device *devices[BLOCK_MAX_DEVICES];

static bool name_is_used(const char *name)
{
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++)
        if (devices[i] && devices[i]->name && !strcmp(devices[i]->name, name))
            return true;
    return false;
}

static void make_name(struct block_device *dev)
{
    char letter = 'a';

    /* There are more letters than devices. */
    do
        ksnprintf(dev->made_name, sizeof(dev->made_name), "%s%c", dev->prefix, letter++);
    while (name_is_used(dev->made_name));
    dev->name = dev->made_name;
}

int block_register(struct block_device *dev)
{
    int rc = -ENOSPC;

    vfs_lock();
    if (!dev->name)
        make_name(dev);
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

void block_disconnect(struct block_device *dev)
{
    vfs_lock();
    if (!dev->gone) {
        dev->gone = true;
        devfs_remove(dev->node);
        dev->node = NULL;
    }
    vfs_unlock();
}
EXPORT_SYMBOL(block_disconnect);

/* It has its place and its name until now, so that no other disk is taken for it. */
static void forget(struct block_device *dev)
{
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++)
        if (devices[i] == dev)
            devices[i] = NULL;
    if (dev->release)
        dev->release(dev);
}

bool block_get(struct block_device *dev)
{
    bool ok;

    vfs_lock();
    ok = !dev->gone && module_get(dev->owner);
    dev->users += ok;
    vfs_unlock();
    return ok;
}

void block_put(struct block_device *dev)
{
    struct module *owner = dev->owner;

    vfs_lock();
    if (!--dev->users && dev->unregistered)
        forget(dev);
    vfs_unlock();
    module_put(owner);
}

void block_unregister(struct block_device *dev)
{
    vfs_lock();
    block_disconnect(dev);
    dev->unregistered = true;
    if (!dev->users)
        forget(dev);
    else
        klog(KLOG_WARN, "%s: gone while it is in use", dev->name);
    vfs_unlock();
}
EXPORT_SYMBOL(block_unregister);

int block_device_count(void)
{
    return BLOCK_MAX_DEVICES;
}

struct block_device *block_device_at(int index)
{
    if (index < 0 || index >= BLOCK_MAX_DEVICES || !devices[index] || devices[index]->gone)
        return NULL;
    return devices[index];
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

/* ------------------------------------------------------------ requests ----- */

static int transfer_blocks(struct block_device *dev, u64 lba, u32 count, u8 *data, bool write)
{
    return write ? dev->write(dev, lba, count, data) : dev->read(dev, lba, count, data);
}

/* Less than a block, or memory that the device cannot use. */
static int transfer_part(struct block_device *dev, u64 lba, u32 count, u8 *data, bool write)
{
    u32 per_block = 1u << dev->block_shift, offset = (u32)lba & (per_block - 1);
    size_t size = (size_t)per_block * BLOCK_SECTOR_SIZE, length = (size_t)count * BLOCK_SECTOR_SIZE;
    u8 *buffer = kmalloc(size), *part = buffer + offset * BLOCK_SECTOR_SIZE;
    int rc = 0;

    if (!buffer)
        return -ENOMEM;
    if (!write || count < per_block)
        rc = transfer_blocks(dev, lba - offset, per_block, buffer, false);
    if (rc == 0 && write) {
        memcpy(part, data, length);
        rc = transfer_blocks(dev, lba - offset, per_block, buffer, true);
    } else if (rc == 0) {
        memcpy(data, part, length);
    }
    kfree(buffer, size);
    return rc;
}

static int transfer(struct block_device *dev, u64 lba, u32 count, u8 *data, bool write)
{
    u32 per_block = 1u << dev->block_shift;
    bool aligned = !dev->alignment || (uintptr_t)data % dev->alignment == 0;

    while (count) {
        u32 offset = (u32)lba & (per_block - 1), n = count & ~(per_block - 1);
        bool whole = !offset && n && aligned;
        int rc;

        if (!whole)
            n = MIN(count, per_block - offset);
        rc = (whole ? transfer_blocks : transfer_part)(dev, lba, n, data, write);
        if (rc < 0)
            return rc;
        lba += n;
        count -= n;
        data += (size_t)n * BLOCK_SECTOR_SIZE;
    }
    return 0;
}

int block_read(struct block_device *dev, u64 lba, u32 count, void *buf)
{
    if (dev->gone)
        return -EIO;
    if (!in_range(dev, lba, count))
        return -EINVAL;
    return transfer(dev, lba, count, buf, false);
}
EXPORT_SYMBOL(block_read);

int block_write(struct block_device *dev, u64 lba, u32 count, const void *buf)
{
    if (dev->gone)
        return -EIO;
    if (!dev->write)
        return -EROFS;
    if (!in_range(dev, lba, count))
        return -EINVAL;
    return transfer(dev, lba, count, (u8 *)(uintptr_t)buf, true);
}
EXPORT_SYMBOL(block_write);

int block_flush(struct block_device *dev)
{
    if (dev->gone)
        return -EIO;
    return dev->flush ? dev->flush(dev) : 0;
}
EXPORT_SYMBOL(block_flush);
