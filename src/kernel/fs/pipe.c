/*
 * pipe.c - pipes. See pipe.h.
 */
#include <io.h>
#include <kstring.h>
#include <pipe.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>
#include <vfs.h>
#include <vmm.h>
#include <waitqueue.h>
#include <uapi/errno.h>

#define PIPE_CAPACITY 65536

/* A write of up to this many bytes is not mixed with another writer's. */
#define PIPE_BUF 4096

/* write(2) passes at most this many bytes at a time, and each such piece is written
 * whole or not at all. */
_Static_assert(IO_CHUNK <= PIPE_BUF, "a write chunk must fit in PIPE_BUF");

/* One side of a pipe. */
struct pipe_side {
    u32 open;                   /* files that are open for it */
    u32 opened;                 /* how many there have been, which only grows */
    struct wait_queue changed;  /* there may be something to do for this side */
};

struct pipe {
    spinlock_t lock;
    u8 *buf;                    /* a ring of PIPE_CAPACITY bytes */
    u32 head;                   /* the next byte to read */
    u32 count;
    struct pipe_side readers, writers;
};

static bool may_read(const struct file *f)
{
    return (f->f_flags & O_ACCMODE) != O_WRONLY;
}

static bool may_write(const struct file *f)
{
    return (f->f_flags & O_ACCMODE) != O_RDONLY;
}

static struct pipe *pipe_alloc(void)
{
    struct pipe *p = kmalloc_zeroed(sizeof(*p));

    if (!p)
        return NULL;
    p->buf = kmalloc(PIPE_CAPACITY);
    if (!p->buf) {
        kfree(p, sizeof(*p));
        return NULL;
    }
    spinlock_init(&p->lock);
    wait_queue_init(&p->readers.changed);
    wait_queue_init(&p->writers.changed);
    return p;
}

/* ------------------------------------------------------- reading, writing ---- */

static void ring_copy_out(struct pipe *p, u8 *to, u32 n)
{
    u32 first = MIN(n, PIPE_CAPACITY - p->head);

    memcpy(to, p->buf + p->head, first);
    memcpy(to + first, p->buf, n - first);
    p->head = (p->head + n) % PIPE_CAPACITY;
    p->count -= n;
}

static void ring_copy_in(struct pipe *p, const u8 *from, u32 n)
{
    u32 tail = (p->head + p->count) % PIPE_CAPACITY;
    u32 first = MIN(n, PIPE_CAPACITY - tail);

    memcpy(p->buf + tail, from, first);
    memcpy(p->buf, from + first, n - first);
    p->count += n;
}

static ssize_t pipe_try_read(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;
    ssize_t n;

    spinlock_acquire(&p->lock);
    n = (ssize_t)MIN(count, (size_t)p->count);
    if (n)
        ring_copy_out(p, buf, (u32)n);
    else if (p->writers.open)
        n = -EAGAIN;
    spinlock_release(&p->lock);
    if (n > 0)
        wait_queue_wake(&p->writers.changed);
    return n;
}

static ssize_t pipe_try_write(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;
    ssize_t n = (ssize_t)count;

    spinlock_acquire(&p->lock);
    if (!p->readers.open)
        n = -EPIPE;
    else if (PIPE_CAPACITY - p->count < count)
        n = -EAGAIN;
    else
        ring_copy_in(p, buf, (u32)count);
    spinlock_release(&p->lock);
    if (n > 0)
        wait_queue_wake(&p->readers.changed);
    return n;
}

static ssize_t pipe_read(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;

    if (count == 0)
        return 0;
    return file_wait_io(f, &p->readers.changed, pipe_try_read, buf, count);
}

static ssize_t pipe_write(struct file *f, const void *buf, size_t count)
{
    struct pipe *p = f->private;
    ssize_t n;

    if (count == 0)
        return 0;
    n = file_wait_io(f, &p->writers.changed, pipe_try_write, (void *)buf, count);
    if (n == -EPIPE)
        signal_send(current_task(), SIGPIPE);
    return n;
}

static u32 pipe_poll(struct file *f, struct poll_table *table)
{
    struct pipe *p = f->private;
    u32 ready = 0;

    if (may_read(f))
        poll_wait(table, &p->readers.changed);
    if (may_write(f))
        poll_wait(table, &p->writers.changed);
    spinlock_acquire(&p->lock);
    if (may_read(f)) {
        if (p->count)
            ready |= POLL_READABLE;
        /* One that has not come yet has not hung up either. */
        if (!p->writers.open && p->writers.opened != f->f_pos)
            ready |= POLLHUP;
    }
    if (may_write(f)) {
        if (PIPE_CAPACITY - p->count >= PIPE_BUF)
            ready |= POLL_WRITABLE;
        if (!p->readers.open)
            ready |= POLLERR;
    }
    spinlock_release(&p->lock);
    return ready;
}

static int pipe_stat(struct file *f, struct kstat *st)
{
    vfs_stat_inode(vfs_file_inode(f), st);
    return 0;
}

/* ------------------------------------------------------- opening, closing ---- */

static int pipe_release(struct file *f)
{
    struct vfs_inode *in = vfs_file_inode(f);
    struct pipe *p = f->private;
    bool unused;

    vfs_lock();                         /* against pipe_attach() */
    spinlock_acquire(&p->lock);
    p->readers.open -= may_read(f);
    p->writers.open -= may_write(f);
    unused = !p->readers.open && !p->writers.open;
    spinlock_release(&p->lock);
    if (unused) {
        in->i_pipe = NULL;
        kfree(p->buf, PIPE_CAPACITY);
        kfree(p, sizeof(*p));
    } else {
        wait_queue_wake(&p->readers.changed);
        wait_queue_wake(&p->writers.changed);
    }
    vfs_unlock();
    vfs_path_put(&f->path);
    return 0;
}

static const struct file_ops pipe_ops = {
    .stat = pipe_stat,
    .read = pipe_read,
    .write = pipe_write,
    .poll = pipe_poll,
    .release = pipe_release,
};

/* Make a file for the pipe of this inode, which gets one if nobody has it open. f_pos,
 * which a pipe has no other use for, is the number of writers that had been there and
 * gone by then. */
static int pipe_attach(const struct vfs_path *path, u32 flags, struct file **out)
{
    struct vfs_inode *in = path->dentry->d_inode;
    struct pipe *p;
    struct file *f;

    vfs_lock();
    p = in->i_pipe ? in->i_pipe : pipe_alloc();
    f = p ? file_alloc(&pipe_ops, p, flags) : NULL;
    if (!f) {
        if (p && !in->i_pipe) {
            kfree(p->buf, PIPE_CAPACITY);
            kfree(p, sizeof(*p));
        }
        vfs_unlock();
        return -ENOMEM;
    }
    in->i_pipe = p;
    f->ino = in->ino;
    f->path = vfs_path_get(path);
    spinlock_acquire(&p->lock);
    f->f_pos = p->writers.opened - p->writers.open;
    p->readers.open += may_read(f);
    p->readers.opened += may_read(f);
    p->writers.open += may_write(f);
    p->writers.opened += may_write(f);
    spinlock_release(&p->lock);
    wait_queue_wake(&p->readers.changed);
    wait_queue_wake(&p->writers.changed);
    vfs_unlock();
    *out = f;
    return 0;
}

/* Has somebody opened the other side since there were `opened`? They may have closed it
 * again. */
static ssize_t other_side_came(struct file *f, void *side, size_t opened)
{
    const struct pipe_side *other = side;

    (void)f;
    return __atomic_load_n(&other->opened, __ATOMIC_ACQUIRE) != (u32)opened ? 0 : -EAGAIN;
}

static int wait_for_other_side(struct file *f)
{
    struct pipe *p = f->private;
    struct pipe_side *own = may_read(f) ? &p->readers : &p->writers;
    struct pipe_side *other = may_read(f) ? &p->writers : &p->readers;
    u32 opened;
    bool alone;

    spinlock_acquire(&p->lock);
    opened = other->opened;
    alone = !other->open;
    spinlock_release(&p->lock);
    return alone ? (int)file_wait_io(f, &own->changed, other_side_came, other, opened) : 0;
}

int pipe_open(const struct vfs_path *path, u32 flags, struct file **out)
{
    u32 access = flags & O_ACCMODE;
    struct file *f;
    int rc = 0;

    if (access == O_WRONLY && (flags & O_NONBLOCK)) {
        struct pipe *p;

        vfs_lock();
        p = path->dentry->d_inode->i_pipe;
        if (!p || !p->readers.open)
            rc = -ENXIO;
        vfs_unlock();
        if (rc < 0)
            return rc;
    }
    rc = pipe_attach(path, flags, &f);
    if (rc < 0)
        return rc;
    if (access != O_RDWR && !(flags & O_NONBLOCK) && path->dentry->d_inode->nlink)
        rc = wait_for_other_side(f);
    if (rc < 0)
        file_put(f);
    else
        *out = f;
    return rc;
}

int pipe_create(u32 flags, struct file *ends[2])
{
    struct vfs_path path;
    int rc = vfs_unnamed("pipe", VFS_IFIFO | 0600, &path);

    if (rc < 0)
        return rc;
    rc = pipe_attach(&path, O_RDONLY | flags, &ends[0]);
    if (rc == 0) {
        rc = pipe_attach(&path, O_WRONLY | flags, &ends[1]);
        if (rc < 0)
            file_put(ends[0]);
    }
    vfs_path_put(&path);                /* the files have their own */
    return rc;
}
