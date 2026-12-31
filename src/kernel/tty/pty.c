/*
 * pty.c - pseudo-terminals: a terminal whose other end is a program.
 *
 * Opening /dev/ptmx creates a pair and gives its master. The slave is a normal
 * terminal, at /dev/pts/N until the master is closed. What a program writes to the
 * slave can be read from the master, and what is written to the master arrives at
 * the slave as if it had been typed.
 */
#include <devfs.h>
#include <kprintf.h>
#include <kstring.h>
#include <poll.h>
#include <process.h>
#include <tty.h>
#include <vfs.h>
#include <vmm.h>
#include <waitqueue.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include "internal.h"
#include "ldisc.h"

#define PTY_MAX 64

/* Output that the master has not read. A power of two, and the positions only
 * grow. */
#define PTY_OUTPUT_SIZE 4096

struct pty {
    struct tty tty;             /* the slave; its lock is for all of this */
    u32 index;
    bool locked;                /* the slave cannot be opened yet */
    bool was_open;              /* the slave has been open at some time */
    struct devfs_node *node;
    u32 read;
    u32 head;
    u8 output[PTY_OUTPUT_SIZE];

    /* Woken when the master may have something to read, or room to write. */
    struct wait_queue master_changed;
};

static struct devfs_node *pts_dir;

static u64 used_indices;
static spinlock_t index_lock;
_Static_assert(PTY_MAX <= 64, "one bit for each index");

static struct pty *pty_of(struct tty *tty)
{
    return list_entry(tty, struct pty, tty);
}

static int index_alloc(void)
{
    u64 flags = spinlock_irqsave(&index_lock);
    int index = ~used_indices ? __builtin_ctzll(~used_indices) : PTY_MAX;

    if (index < PTY_MAX)
        used_indices |= 1ULL << index;
    spinlock_unlock_irqrestore(&index_lock, flags);
    return index < PTY_MAX ? index : -ENOSPC;
}

static void index_free(u32 index)
{
    u64 flags = spinlock_irqsave(&index_lock);

    used_indices &= ~(1ULL << index);
    spinlock_unlock_irqrestore(&index_lock, flags);
}

/* ------------------------------------------------------------- the slave ----- */

static size_t slave_room(struct tty *tty)
{
    const struct pty *p = pty_of(tty);

    return PTY_OUTPUT_SIZE - (p->head - p->read);
}

static void slave_write(struct tty *tty, const u8 *buf, size_t count)
{
    struct pty *p = pty_of(tty);

    for (size_t i = 0; i < count; i++)
        p->output[p->head++ % PTY_OUTPUT_SIZE] = buf[i];
    wait_queue_wake(&p->master_changed);
}

static void slave_changed(struct tty *tty)
{
    wait_queue_wake(&pty_of(tty)->master_changed);
}

static void pty_free(struct tty *tty)
{
    struct pty *p = pty_of(tty);

    index_free(p->index);
    kfree(p, sizeof(*p));
}

static const struct tty_ops slave_ops = {
    .room = slave_room,
    .write = slave_write,
    .input_taken = slave_changed,
    .last_close = slave_changed,
    .free = pty_free,
};

/* /dev/pts/N. The master takes the node away before its reference to the terminal
 * goes, so `data` is valid here. */
static int slave_open(void *data, u32 flags, struct file **out)
{
    struct pty *p = data;
    int rc;

    if (__atomic_load_n(&p->locked, __ATOMIC_ACQUIRE))
        return -EIO;
    rc = tty_open_file(&p->tty, flags, out);
    if (rc == 0)
        __atomic_store_n(&p->was_open, true, __ATOMIC_RELEASE);
    return rc;
}

/* ------------------------------------------------------------- the master ---- */

/* Every program at the other end has gone. More may come. */
static bool slave_gone(const struct pty *p)
{
    return p->was_open && p->tty.files == 0;
}

static ssize_t master_try_read(struct file *f, void *buf, size_t count)
{
    struct pty *p = f->private;
    u64 flags = spinlock_irqsave(&p->tty.lock);
    size_t n = MIN(count, (size_t)(p->head - p->read));
    ssize_t rc = (ssize_t)n;

    for (size_t i = 0; i < n; i++)
        ((u8 *)buf)[i] = p->output[p->read++ % PTY_OUTPUT_SIZE];
    if (n == 0)
        rc = slave_gone(p) ? -EIO : -EAGAIN;
    spinlock_unlock_irqrestore(&p->tty.lock, flags);
    if (n)
        wait_queue_wake(&p->tty.changed);
    return rc;
}

static ssize_t master_try_write(struct file *f, void *buf, size_t count)
{
    struct pty *p = f->private;
    size_t n = tty_receive(&p->tty, buf, count);

    return n ? (ssize_t)n : -EAGAIN;
}

static ssize_t master_read(struct file *f, void *buf, size_t count)
{
    struct pty *p = f->private;

    return file_wait_io(f, &p->master_changed, master_try_read, buf, count);
}

static ssize_t master_write(struct file *f, const void *buf, size_t count)
{
    struct pty *p = f->private;
    size_t done = 0;

    while (done < count) {
        ssize_t n = file_wait_io(f, &p->master_changed, master_try_write,
                                 (u8 *)buf + done, count - done);

        if (n < 0)
            return done ? (ssize_t)done : n;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static u32 master_poll(struct file *f, struct poll_table *table)
{
    struct pty *p = f->private;
    u32 ready = 0;
    u64 flags;

    poll_wait(table, &p->master_changed);
    flags = spinlock_irqsave(&p->tty.lock);
    if (p->head != p->read)
        ready |= POLL_READABLE;
    if (ldisc_has_room(&p->tty))
        ready |= POLL_WRITABLE;
    if (slave_gone(p))
        ready |= POLLHUP;
    spinlock_unlock_irqrestore(&p->tty.lock, flags);
    return ready;
}

/* Open the slave without going through its name, for a program that sees another
 * /dev. It does not have to be unlocked. */
static long open_peer(struct pty *p, u32 open_flags)
{
    struct file *f;
    int rc;

    if (open_flags & ~(u32)(O_ACCMODE | O_NOCTTY | O_NONBLOCK | O_CLOEXEC))
        return -EINVAL;
    rc = tty_open_file(&p->tty, open_flags & ~O_CLOEXEC, &f);
    if (rc < 0)
        return rc;
    __atomic_store_n(&p->was_open, true, __ATOMIC_RELEASE);
    rc = fd_install(current_task(), f, open_flags & O_CLOEXEC ? FD_CLOEXEC : 0);
    if (rc < 0)
        file_put(f);
    return rc;
}

static long master_ioctl(struct file *f, unsigned long request, void *arg)
{
    struct pty *p = f->private;
    int value;

    switch (request) {
    case TIOCGPTN:
        value = (int)p->index;
        break;
    case TIOCGPTLCK:
        value = __atomic_load_n(&p->locked, __ATOMIC_ACQUIRE);
        break;
    case FIONREAD:
        value = (int)(PTY_OUTPUT_SIZE - slave_room(&p->tty));
        break;
    case TIOCSPTLCK:
        if (copy_from_user(&value, (u64)arg, sizeof(value)) < 0)
            return -EFAULT;
        __atomic_store_n(&p->locked, value != 0, __ATOMIC_RELEASE);
        return 0;
    case TIOCGPTPEER:
        return open_peer(p, (u32)(u64)arg);
    case TIOCSCTTY:
    case TIOCNOTTY:
        return -ENOTTY;         /* the slave can be that, the master cannot */
    default:
        return tty_ioctl(&p->tty, request, arg);
    }
    return copy_to_user((u64)arg, &value, sizeof(value)) < 0 ? -EFAULT : 0;
}

static int master_stat(struct file *f, struct kstat *st)
{
    (void)f;
    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFCHR | 0666;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->rdev = DEV_PTMX;
    return 0;
}

static int master_release(struct file *f)
{
    struct pty *p = f->private;

    devfs_remove(p->node);
    tty_hang_up(&p->tty);
    tty_put(&p->tty);
    return 0;
}

static const struct file_ops master_ops = {
    .read = master_read,
    .write = master_write,
    .ioctl = master_ioctl,
    .poll = master_poll,
    .stat = master_stat,
    .release = master_release,
};

/* /dev/ptmx */
static int master_open(void *data, u32 flags, struct file **out)
{
    struct pty *p;
    char name[12];
    int index = index_alloc();

    (void)data;
    if (index < 0)
        return index;
    p = kmalloc_zeroed(sizeof(*p));
    if (!p) {
        index_free((u32)index);
        return -ENOMEM;
    }
    p->index = (u32)index;
    p->locked = true;
    wait_queue_init(&p->master_changed);
    tty_setup(&p->tty, &slave_ops, DEV_PTS((u32)index));

    ksnprintf(name, sizeof(name), "%d", index);
    p->node = devfs_add(pts_dir, name, 0620, p->tty.rdev, slave_open, p);
    if (p->node)
        *out = file_alloc(&master_ops, p, flags & ~O_NOCTTY);
    if (p->node && *out)
        return 0;
    devfs_remove(p->node);
    tty_put(&p->tty);
    return -ENOMEM;
}

void pty_init(void)
{
    pts_dir = devfs_mkdir("pts");
    devfs_add(NULL, "ptmx", 0666, DEV_PTMX, master_open, NULL);
}
