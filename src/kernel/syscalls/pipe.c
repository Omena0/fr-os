/*
 * pipe.c - pipe(2): a byte queue with a descriptor at each end.
 */
#include <types.h>
#include <io.h>
#include <kstring.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <spinlock.h>
#include <syscall.h>
#include <task.h>
#include <vfs.h>
#include <vmm.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

#define PIPE_CAPACITY 65536

/* A write of up to this many bytes is not mixed with another writer's. */
#define PIPE_BUF 4096

/* write(2) passes at most this many bytes at a time, and each such piece is written
 * whole or not at all. */
_Static_assert(IO_CHUNK <= PIPE_BUF, "a write chunk must fit in PIPE_BUF");

struct pipe {
    spinlock_t lock;
    u8 *buf;                    /* a ring of PIPE_CAPACITY bytes */
    u32 head;                   /* the next byte to read */
    u32 count;
    bool read_closed;
    bool write_closed;
    refcount_t refs;            /* one for each end */
    struct wait_queue readable; /* there is more to read, or no writer */
    struct wait_queue writable; /* there is more room, or no reader */
};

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
    refcount_set(&p->refs, 2);
    wait_queue_init(&p->readable);
    wait_queue_init(&p->writable);
    return p;
}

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
    else if (!p->write_closed)
        n = -EAGAIN;
    spinlock_release(&p->lock);
    if (n > 0)
        wait_queue_wake(&p->writable);
    return n;
}

static ssize_t pipe_try_write(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;
    ssize_t n = (ssize_t)count;

    spinlock_acquire(&p->lock);
    if (p->read_closed)
        n = -EPIPE;
    else if (PIPE_CAPACITY - p->count < count)
        n = -EAGAIN;
    else
        ring_copy_in(p, buf, (u32)count);
    spinlock_release(&p->lock);
    if (n > 0)
        wait_queue_wake(&p->readable);
    return n;
}

static ssize_t pipe_read_op(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;

    if (count == 0)
        return 0;
    return file_wait_io(f, &p->readable, pipe_try_read, buf, count);
}

static ssize_t pipe_write_op(struct file *f, const void *buf, size_t count)
{
    struct pipe *p = f->private;
    ssize_t n;

    if (count == 0)
        return 0;
    n = file_wait_io(f, &p->writable, pipe_try_write, (void *)buf, count);
    if (n == -EPIPE)
        signal_send(current_task(), SIGPIPE);
    return n;
}

static bool is_write_end(const struct file *f)
{
    return (f->f_flags & O_ACCMODE) == O_WRONLY;
}

static u32 pipe_poll_op(struct file *f, struct poll_table *table)
{
    struct pipe *p = f->private;
    u32 ready = 0;

    poll_wait(table, is_write_end(f) ? &p->writable : &p->readable);
    spinlock_acquire(&p->lock);
    if (is_write_end(f)) {
        if (PIPE_CAPACITY - p->count >= PIPE_BUF)
            ready |= POLL_WRITABLE;
        if (p->read_closed)
            ready |= POLLERR;
    } else {
        if (p->count)
            ready |= POLL_READABLE;
        if (p->write_closed)
            ready |= POLLHUP;
    }
    spinlock_release(&p->lock);
    return ready;
}

static int pipe_release(struct file *f)
{
    struct pipe *p = f->private;

    spinlock_acquire(&p->lock);
    if (is_write_end(f))
        p->write_closed = true;
    else
        p->read_closed = true;
    spinlock_release(&p->lock);
    wait_queue_wake(is_write_end(f) ? &p->readable : &p->writable);

    if (refcount_dec_and_test(&p->refs)) {
        kfree(p->buf, PIPE_CAPACITY);
        kfree(p, sizeof(*p));
    }
    return 0;
}

/* Both ends are the same file. */
static int pipe_stat(struct file *f, struct kstat *st)
{
    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFIFO | 0600;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->ino = (u32)((uintptr_t)f->private >> 4);
    return 0;
}

static const struct file_ops pipe_ops = {
    .stat = pipe_stat,
    .read = pipe_read_op,
    .write = pipe_write_op,
    .poll = pipe_poll_op,
    .release = pipe_release,
};

static long do_pipe(u64 upair, u32 flags)
{
    struct task *t = current_task();
    struct pipe *p;
    int pair[2];

    if (flags & ~(u32)(O_CLOEXEC | O_NONBLOCK))
        return -EINVAL;
    if (!user_range_ok(t->mm, upair, sizeof(pair)))
        return -EFAULT;
    p = pipe_alloc();
    if (!p)
        return -ENOMEM;

    /* fd_create() closes its end if it fails. */
    pair[0] = (int)fd_create(&pipe_ops, p, O_RDONLY | flags);
    pair[1] = (int)fd_create(&pipe_ops, p, O_WRONLY | flags);
    if (pair[0] >= 0 && pair[1] >= 0) {
        if (copy_to_user(upair, pair, sizeof(pair)) >= 0)
            return 0;
        fd_close(t, pair[0]);
        fd_close(t, pair[1]);
        return -EFAULT;
    }
    for (int end = 0; end < 2; end++)
        if (pair[end] >= 0)
            fd_close(t, pair[end]);
    return pair[0] < 0 ? pair[0] : pair[1];
}

long sc_pipe(struct syscall_regs *r)
{
    return do_pipe(arg0(r), 0);
}

long sc_pipe2(struct syscall_regs *r)
{
    return do_pipe(arg0(r), (u32)arg1(r));
}
