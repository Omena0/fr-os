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
#include <procfs.h>
#include <textbuf.h>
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

    list_init(&dev->partitions);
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
    if (rc < 0) {
        klog(KLOG_ERROR, "%s: cannot add it: error %d", dev->name, -rc);
    } else {
        klog(KLOG_INFO, "%s: %llu sectors (%llu KiB)%s", dev->name,
             (unsigned long long)dev->sectors, (unsigned long long)dev->sectors / 2,
             dev->write ? "" : ", read-only");
        block_add_partitions(dev);
    }
    vfs_unlock();
    return rc;
}
EXPORT_SYMBOL(block_register);

void block_disconnect(struct block_device *dev)
{
    vfs_lock();
    if (!dev->gone) {
        dev->gone = true;
        devfs_remove(dev->node);
        dev->node = NULL;
        block_disconnect_partitions(dev);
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
    block_free_partitions(dev);
    if (dev->release)
        dev->release(dev);
}

static struct block_device *whole_disk(struct block_device *dev)
{
    return dev->disk ? dev->disk : dev;
}

bool block_get(struct block_device *dev)
{
    bool ok;

    vfs_lock();
    ok = !dev->gone && module_get(dev->owner);
    whole_disk(dev)->users += ok;
    vfs_unlock();
    return ok;
}

void block_put(struct block_device *dev)
{
    struct module *owner = dev->owner;

    vfs_lock();
    dev = whole_disk(dev);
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
    const struct block_device *disk = dev->disk ? dev->disk : dev;

    for (int i = 0; i < BLOCK_MAX_DEVICES; i++)
        if (devices[i] == disk)
            return DEV_DISK(i) + dev->number;
    return 0;
}

typedef bool (*device_test)(const struct block_device *dev, const void *arg);

/* The first device of a disk, which may be the disk itself, for which `test` is true. */
static struct block_device *find_on(struct block_device *disk, device_test test, const void *arg)
{
    struct block_device *p;

    if (test(disk, arg))
        return disk;
    list_for_each_entry(p, &disk->partitions, partitions)
        if (test(p, arg))
            return p;
    return NULL;
}

static bool has_number(const struct block_device *dev, const void *number)
{
    return dev->number == *(const unsigned *)number;
}

struct block_device *block_device_find(u32 number)
{
    unsigned partition = DEV_MINOR(number) % DEV_DISK_MINORS;
    struct block_device *disk;

    if (DEV_MAJOR(number) != DEV_MAJOR(DEV_DISK(0)))
        return NULL;
    disk = block_device_at((int)(DEV_MINOR(number) / DEV_DISK_MINORS));
    return disk ? find_on(disk, has_number, &partition) : NULL;
}

static bool has_name(const struct block_device *dev, const void *name)
{
    return !strcmp(dev->name, name);
}

struct block_device *block_device_named(const char *name)
{
    struct block_device *found = NULL;

    if (!strncmp(name, "/dev/", 5))
        name += 5;
    for (int i = 0; i < BLOCK_MAX_DEVICES && !found; i++)
        if (block_device_at(i))
            found = find_on(devices[i], has_name, name);
    return found;
}

static bool is_mounted(const struct block_device *dev, const void *arg)
{
    (void)arg;
    return dev->super && !(dev->super->s_flags & VFS_RDONLY);
}

static bool is_written(const struct block_device *dev, const void *arg)
{
    (void)arg;
    return dev->writers != 0;
}

/* Two partitions have nothing to do with each other, but the disk has with both. */
static bool any_sharing(const struct block_device *dev, device_test test)
{
    if (dev->disk)
        return test(dev, NULL) || test(dev->disk, NULL);
    return find_on((struct block_device *)(uintptr_t)dev, test, NULL) != NULL;
}

bool block_is_mounted(const struct block_device *dev)
{
    return any_sharing(dev, is_mounted);
}

bool block_is_written(const struct block_device *dev)
{
    return any_sharing(dev, is_written);
}

/* ---------------------------------------------------- /proc/partitions ---- */

static void show_device(const struct block_device *dev, struct textbuf *out)
{
    u32 number = block_device_number(dev);

    text_printf(out, "%4u %7u %10llu %s\n", DEV_MAJOR(number), DEV_MINOR(number),
                (unsigned long long)dev->sectors / 2, dev->name);
}

static void show_partitions(struct textbuf *out)
{
    const struct block_device *p;

    text_printf(out, "major minor  #blocks  name\n\n");
    vfs_lock();
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++) {
        if (!block_device_at(i))
            continue;
        show_device(devices[i], out);
        list_for_each_entry(p, &devices[i]->partitions, partitions)
            show_device(p, out);
    }
    vfs_unlock();
}

static int block_init(void)
{
    return procfs_add("partitions", show_partitions);
}

module_init(block_init);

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
    return transfer(whole_disk(dev), dev->first + lba, count, buf, false);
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
    return transfer(whole_disk(dev), dev->first + lba, count, (u8 *)(uintptr_t)buf, true);
}
EXPORT_SYMBOL(block_write);

int block_flush(struct block_device *dev)
{
    if (dev->gone)
        return -EIO;
    dev = whole_disk(dev);
    return dev->flush ? dev->flush(dev) : 0;
}
EXPORT_SYMBOL(block_flush);
