/*
 * mem_devices.c - devices without any hardware: /dev/null, which takes everything
 * and gives nothing, /dev/zero, which gives zeros, /dev/full, where every write
 * fails because there is no space, and /dev/random, which gives random numbers.
 */
#include <devfs.h>
#include <kstring.h>
#include <module.h>
#include <process.h>
#include <random.h>
#include <vfs.h>
#include <uapi/device.h>
#include <uapi/errno.h>

struct mem_device {
    const char *name;
    u32 rdev;
    const struct file_ops *ops;
};

static ssize_t read_nothing(struct file *f, void *buf, size_t count)
{
    (void)f, (void)buf, (void)count;
    return 0;
}

static ssize_t read_zeros(struct file *f, void *buf, size_t count)
{
    (void)f;
    memset(buf, 0, count);
    return (ssize_t)count;
}

static ssize_t read_random(struct file *f, void *buf, size_t count)
{
    (void)f;
    random_bytes(buf, count);
    return (ssize_t)count;
}

/* Whoever writes may know what it is, so this can only add to what is there. */
static ssize_t write_random(struct file *f, const void *buf, size_t count)
{
    (void)f;
    for (size_t at = 0; at < count; at += sizeof(u64)) {
        u64 value = 0;

        memcpy(&value, (const u8 *)buf + at, MIN(count - at, sizeof(value)));
        random_add(value);
    }
    return (ssize_t)count;
}

/* Each mapping of /dev/zero is memory of its own. */
static int map_zeros(struct file *f, u64 len, bool shared, struct file **out)
{
    (void)f;
    *out = NULL;
    return shared ? vfs_memory_file("dev/zero", len, out) : 0;
}

static ssize_t write_away(struct file *f, const void *buf, size_t count)
{
    (void)f, (void)buf;
    return (ssize_t)count;
}

static ssize_t write_full(struct file *f, const void *buf, size_t count)
{
    (void)f, (void)buf, (void)count;
    return -ENOSPC;
}

static int mem_stat(struct file *f, struct kstat *st)
{
    const struct mem_device *dev = f->private;

    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFCHR | 0666;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->rdev = dev->rdev;
    return 0;
}

static const struct file_ops null_ops = {
    .read = read_nothing, .write = write_away, .stat = mem_stat,
};
static const struct file_ops zero_ops = {
    .read = read_zeros, .write = write_away, .stat = mem_stat, .mmap = map_zeros,
};
static const struct file_ops full_ops = {
    .read = read_zeros, .write = write_full, .stat = mem_stat,
};

static const struct file_ops random_ops = {
    .read = read_random, .write = write_random, .stat = mem_stat,
};

static const struct mem_device devices[] = {
    { "null", DEV_NULL, &null_ops },
    { "zero", DEV_ZERO, &zero_ops },
    { "full", DEV_FULL, &full_ops },
    { "random", DEV_RANDOM, &random_ops },
    { "urandom", DEV_URANDOM, &random_ops },
};

static int mem_open(void *data, u32 flags, struct file **out)
{
    const struct mem_device *dev = data;

    *out = file_alloc(dev->ops, data, flags);
    return *out ? 0 : -ENOMEM;
}

static int mem_devices_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(devices); i++)
        devfs_add(NULL, devices[i].name, 0666, devices[i].rdev, mem_open,
                  (void *)&devices[i]);
    return 0;
}

module_init(mem_devices_init);
