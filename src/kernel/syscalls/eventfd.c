/*
 * eventfd.c - eventfd(2): a counter behind a descriptor.
 *
 * A write adds to the counter. A read takes all of it, or one with EFD_SEMAPHORE. A
 * read waits while it is 0, and a write while it would overflow.
 */
#include <types.h>
#include <kstring.h>
#include <poll.h>
#include <process.h>
#include <spinlock.h>
#include <syscall.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

#define EVENTFD_MAX 0xFFFFFFFFFFFFFFFEULL

struct eventfd {
    spinlock_t lock;
    u64 count;
    bool semaphore;
    struct wait_queue changed;
};

static ssize_t eventfd_try_read(struct file *f, void *buf, size_t count)
{
    struct eventfd *ef = f->private;
    u64 taken;

    (void)count;
    spinlock_acquire(&ef->lock);
    taken = ef->semaphore ? ef->count != 0 : ef->count;
    ef->count -= taken;
    spinlock_release(&ef->lock);
    if (!taken)
        return -EAGAIN;
    memcpy(buf, &taken, sizeof(taken));
    wait_queue_wake(&ef->changed);
    return sizeof(taken);
}

static ssize_t eventfd_try_write(struct file *f, void *buf, size_t count)
{
    struct eventfd *ef = f->private;
    bool fits;
    u64 add;

    (void)count;
    memcpy(&add, buf, sizeof(add));
    spinlock_acquire(&ef->lock);
    fits = add <= EVENTFD_MAX - ef->count;
    if (fits)
        ef->count += add;
    spinlock_release(&ef->lock);
    if (!fits)
        return -EAGAIN;
    wait_queue_wake(&ef->changed);
    return sizeof(add);
}

static ssize_t eventfd_read_op(struct file *f, void *buf, size_t count)
{
    struct eventfd *ef = f->private;

    if (count < sizeof(u64))
        return -EINVAL;
    return file_wait_io(f, &ef->changed, eventfd_try_read, buf, count);
}

static ssize_t eventfd_write_op(struct file *f, const void *buf, size_t count)
{
    struct eventfd *ef = f->private;
    u64 add;

    if (count < sizeof(add))
        return -EINVAL;
    memcpy(&add, buf, sizeof(add));
    if (add > EVENTFD_MAX)
        return -EINVAL;
    return file_wait_io(f, &ef->changed, eventfd_try_write, &add, sizeof(add));
}

static u32 eventfd_poll_op(struct file *f, struct poll_table *table)
{
    struct eventfd *ef = f->private;
    u64 count;

    poll_wait(table, &ef->changed);
    spinlock_acquire(&ef->lock);
    count = ef->count;
    spinlock_release(&ef->lock);
    return (count ? POLL_READABLE : 0) |
           (count < EVENTFD_MAX ? POLL_WRITABLE : 0);
}

static int eventfd_release(struct file *f)
{
    kfree(f->private, sizeof(struct eventfd));
    return 0;
}

static const struct file_ops eventfd_ops = {
    .name = "eventfd",
    .read = eventfd_read_op,
    .write = eventfd_write_op,
    .poll = eventfd_poll_op,
    .release = eventfd_release,
};

long sc_eventfd2(struct syscall_regs *r)
{
    u32 flags = (u32)arg1(r);
    struct eventfd *ef;

    if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK))
        return -EINVAL;
    ef = kmalloc_zeroed(sizeof(*ef));
    if (!ef)
        return -ENOMEM;
    spinlock_init(&ef->lock);
    wait_queue_init(&ef->changed);
    ef->count = (u32)arg0(r);
    ef->semaphore = (flags & EFD_SEMAPHORE) != 0;
    return fd_create(&eventfd_ops, ef,
                     O_RDWR | (flags & (EFD_CLOEXEC | EFD_NONBLOCK)));
}
