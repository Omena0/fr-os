/*
 * block_file.c - block devices as files in /dev. Nothing is cached here: what is written
 * goes to the device at once.
 */
#include <block.h>
#include <devfs.h>
#include <kstring.h>
#include <module.h>
#include <process.h>
#include <vfs.h>
#include <vmm.h>
#include <uapi/blkdev.h>
#include <uapi/errno.h>

/* The most that one request moves: IO_CHUNK at any position. */
#define WINDOW_SECTORS (IO_CHUNK / BLOCK_SECTOR_SIZE + 1)

static u64 device_bytes(const struct block_device *dev)
{
    return dev->sectors * BLOCK_SECTOR_SIZE;
}

static bool opened_for_writing(const struct file *f)
{
    return (f->f_flags & O_ACCMODE) != O_RDONLY;
}

/*
 * Move `count` bytes at the position of the file. A write changes the sectors at the
 * ends only in part, so they are read first.
 */
static ssize_t device_io(struct file *f, void *in, const void *out, size_t count)
{
    struct block_device *dev = f->private;
    u64 size = device_bytes(dev), first = f->f_pos / BLOCK_SECTOR_SIZE;
    size_t offset = f->f_pos % BLOCK_SECTOR_SIZE;
    u32 sectors;
    u8 *window;
    int rc = 0;

    if (f->f_pos >= size)
        return out ? -ENOSPC : 0;
    count = MIN(MIN(count, (size_t)IO_CHUNK), (size_t)(size - f->f_pos));
    sectors = (u32)((offset + count + BLOCK_SECTOR_SIZE - 1) / BLOCK_SECTOR_SIZE);
    window = kmalloc(WINDOW_SECTORS * BLOCK_SECTOR_SIZE);
    if (!window)
        return -ENOMEM;
    vfs_lock();                 /* which is what keeps the drivers from each other */
    if (!out || offset || count % BLOCK_SECTOR_SIZE)
        rc = block_read(dev, first, sectors, window);
    if (rc == 0 && out) {
        memcpy(window + offset, out, count);
        rc = block_write(dev, first, sectors, window);
    } else if (rc == 0) {
        memcpy(in, window + offset, count);
    }
    vfs_unlock();
    kfree(window, WINDOW_SECTORS * BLOCK_SECTOR_SIZE);
    if (rc < 0)
        return rc;
    f->f_pos += count;
    return (ssize_t)count;
}

static ssize_t device_read(struct file *f, void *buf, size_t count)
{
    return device_io(f, buf, NULL, count);
}

static ssize_t device_write(struct file *f, const void *buf, size_t count)
{
    return device_io(f, NULL, buf, count);
}

static u64 device_size(struct file *f)
{
    return device_bytes(f->private);
}

static int device_fsync(struct file *f)
{
    int rc;

    vfs_lock();
    rc = block_flush(f->private);
    vfs_unlock();
    return rc;
}

static int device_stat(struct file *f, struct kstat *st)
{
    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFBLK | 0660;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->rdev = block_device_number(f->private);
    return 0;
}

static long device_ioctl(struct file *f, unsigned long request, void *arg)
{
    const struct block_device *dev = f->private;
    u64 bytes = device_bytes(dev);
    int value;

    switch (request) {
    case BLKFLSBUF:
        return device_fsync(f);
    case BLKGETSIZE64:
        return copy_to_user((u64)arg, &bytes, sizeof(bytes)) < 0 ? -EFAULT : 0;
    case BLKSSZGET:
        value = BLOCK_SECTOR_SIZE;
        break;
    case BLKROGET:
        value = !dev->write;
        break;
    default:
        return -ENOTTY;
    }
    return copy_to_user((u64)arg, &value, sizeof(value)) < 0 ? -EFAULT : 0;
}

static int device_release(struct file *f)
{
    struct block_device *dev = f->private;

    if (opened_for_writing(f)) {
        vfs_lock();
        dev->writers--;
        block_flush(dev);
        vfs_unlock();
    }
    module_put(dev->owner);
    return 0;
}

static const struct file_ops block_file_ops = {
    .read = device_read,
    .write = device_write,
    .ioctl = device_ioctl,
    .stat = device_stat,
    .size = device_size,
    .fsync = device_fsync,
    .release = device_release,
};

static int device_open(void *data, u32 flags, struct file **out)
{
    struct block_device *dev = data;
    bool write = (flags & O_ACCMODE) != O_RDONLY;

    if (write && !dev->write)
        return -EROFS;
    /* The filesystem has its own idea of what is on the disk. */
    if (write && dev->super && !(dev->super->s_flags & VFS_RDONLY))
        return -EBUSY;
    if (!module_get(dev->owner))
        return -ENXIO;
    *out = file_alloc(&block_file_ops, dev, flags);
    if (!*out) {
        module_put(dev->owner);
        return -ENOMEM;
    }
    dev->writers += write;
    return 0;
}

int block_add_node(struct block_device *dev)
{
    dev->node = devfs_add_block(dev->name, 0660, block_device_number(dev), device_open, dev);
    return dev->node ? 0 : -ENOMEM;
}
