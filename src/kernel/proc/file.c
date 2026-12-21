/*
 * file.c — file objects, the console file, and the per-process descriptor
 * table.
 *
 * There is no filesystem yet; this is the whole VFS-shaped surface. A `struct
 * file` is a reference-counted open object with an operations table, and a task
 * holds an array of pointers to them. The console is the only device, exposed
 * as fds 0/1/2 for every process.
 *
 * Kept separate from the process lifecycle: descriptor and file lifetimes are
 * a reusable component (a future filesystem or device driver plugs into the
 * same ops table), while fork/exec/wait are process policy.
 */
#include <stdbool.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <kstring.h>
#include <task.h>
#include <process.h>
#include <vmm.h>
#include <tty.h>
#include <uapi/syscall.h>
#include <uapi/errno.h>
#include "console.h"

/* ---------------------------------------------------------------- files ----- */

static spinlock_t file_lock = SPINLOCK_INIT;
static struct list_head file_list = LIST_HEAD_INIT(file_list);

struct file *file_alloc(const struct file_ops *ops, void *private, u32 flags)
{
    struct file *f = kmalloc_zeroed(sizeof(*f));

    if (!f)
        return NULL;

    f->ops = ops;
    f->private = private;
    f->f_flags = flags;
    f->f_pos = 0;
    refcount_set(&f->refs, 1);
    /* A synthetic inode. There is no filesystem yet, so the number only has
     * to be stable and distinct per open object, which the address is. */
    f->ino = (u32)(((u64)f >> 4) & 0xffffff);
    list_init(&f->all_node);

    u64 flags_saved = spinlock_irqsave(&file_lock);

    list_add_tail(&f->all_node, &file_list);
    spinlock_unlock_irqrestore(&file_lock, flags_saved);
    return f;
}

void file_get(struct file *f)
{
    if (f)
        refcount_inc(&f->refs);
}

void file_put(struct file *f)
{
    if (!f)
        return;
    if (!refcount_dec_and_test(&f->refs))
        return;

    if (f->ops && f->ops->release)
        f->ops->release(f);

    u64 flags = spinlock_irqsave(&file_lock);

    if (!list_empty(&f->all_node)) {
        list_del(&f->all_node);
        list_init(&f->all_node);
    }
    spinlock_unlock_irqrestore(&file_lock, flags);
    kfree(f, sizeof(*f));
}

/* ------------------------------------------------------ descriptor tables -- */

struct fd_table *fd_table_create(void)
{
    struct fd_table *table = kmalloc_zeroed(sizeof(*table));

    if (!table)
        return NULL;
    spinlock_init(&table->lock);
    refcount_set(&table->refs, 1);
    return table;
}

void fd_table_get(struct fd_table *table)
{
    if (table)
        refcount_inc(&table->refs);
}

void fd_table_put(struct fd_table *table)
{
    if (!table || !refcount_dec_and_test(&table->refs))
        return;

    /*
     * No task owns the table now, so no new fd_get() can begin. Detach each
     * slot under the table lock but drop its file reference after unlocking:
     * pipe release may wake tasks and must not run inside this lock.
     */
    for (u32 i = 0; i < TASK_MAX_FDS; i++) {
        struct file *f;
        u64 flags = spinlock_irqsave(&table->lock);

        f = table->files[i];
        table->files[i] = NULL;
        table->flags[i] = 0;
        spinlock_unlock_irqrestore(&table->lock, flags);

        if (f)
            file_put(f);
    }

    kfree(table, sizeof(*table));
}

int fd_table_inherit(struct task *child, struct task *parent, bool share)
{
    struct fd_table *source;
    struct fd_table *replacement;

    if (!child || !parent || !parent->fdtable || !child->fdtable)
        return -EINVAL;

    source = parent->fdtable;
    if (share) {
        fd_table_get(source);
        replacement = child->fdtable;
        child->fdtable = source;
        fd_table_put(replacement);
        return 0;
    }

    replacement = fd_table_create();
    if (!replacement)
        return -ENOMEM;

    {
        u64 flags = spinlock_irqsave(&source->lock);

        for (u32 i = 0; i < TASK_MAX_FDS; i++) {
            struct file *f = source->files[i];

            if (!f)
                continue;
            file_get(f);
            replacement->files[i] = f;
            replacement->flags[i] = source->flags[i];
        }

        spinlock_unlock_irqrestore(&source->lock, flags);
    }

    struct fd_table *old = child->fdtable;
    child->fdtable = replacement;
    fd_table_put(old);
    return 0;
}

int fd_install(struct task *t, struct file *f)
{
    struct fd_table *table;
    int result = -EMFILE;

    if (!t || !f || !(table = t->fdtable))
        return -EMFILE;

    u64 flags = spinlock_irqsave(&table->lock);
    for (u32 i = 0; i < TASK_MAX_FDS; i++) {
        if (table->files[i])
            continue;
        table->files[i] = f; /* transfers the caller's reference */
        table->flags[i] = 0;
        result = (int)i;
        break;
    }
    spinlock_unlock_irqrestore(&table->lock, flags);
    return result;
}

struct file *fd_get(struct task *t, int fd)
{
    struct fd_table *table;
    struct file *f = NULL;

    if (!t || !(table = t->fdtable) ||
        fd < 0 || (u32)fd >= TASK_MAX_FDS)
        return NULL;

    u64 flags = spinlock_irqsave(&table->lock);
    f = table->files[fd];
    if (f)
        file_get(f);
    spinlock_unlock_irqrestore(&table->lock, flags);
    return f;
}

int fd_close(struct task *t, int fd)
{
    struct fd_table *table;
    struct file *f;

    if (!t || !(table = t->fdtable) ||
        fd < 0 || (u32)fd >= TASK_MAX_FDS)
        return -EBADF;

    u64 flags = spinlock_irqsave(&table->lock);
    f = table->files[fd];
    if (!f) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }
    table->files[fd] = NULL;
    table->flags[fd] = 0;
    spinlock_unlock_irqrestore(&table->lock, flags);

    file_put(f);
    return 0;
}

int fd_get_flags(struct task *t, int fd, u8 *out)
{
    struct fd_table *table;

    if (!t || !out || !(table = t->fdtable) ||
        fd < 0 || (u32)fd >= TASK_MAX_FDS)
        return -EBADF;

    u64 flags = spinlock_irqsave(&table->lock);
    if (!table->files[fd]) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }
    *out = table->flags[fd];
    spinlock_unlock_irqrestore(&table->lock, flags);
    return 0;
}

int fd_set_flags(struct task *t, int fd, u8 value)
{
    struct fd_table *table;

    if (!t || !(table = t->fdtable) ||
        fd < 0 || (u32)fd >= TASK_MAX_FDS)
        return -EBADF;

    u64 flags = spinlock_irqsave(&table->lock);
    if (!table->files[fd]) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }
    table->flags[fd] = value;
    spinlock_unlock_irqrestore(&table->lock, flags);
    return 0;
}

int fd_dup_min(struct task *t, int oldfd, int minfd, bool cloexec)
{
    struct fd_table *table;
    int result = -EBADF;

    if (!t || !(table = t->fdtable) ||
        oldfd < 0 || (u32)oldfd >= TASK_MAX_FDS ||
        minfd < 0 || minfd >= TASK_MAX_FDS)
        return -EINVAL;

    u64 flags = spinlock_irqsave(&table->lock);
    struct file *f = table->files[oldfd];

    if (!f) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }

    result = -EMFILE;
    for (u32 i = (u32)minfd; i < TASK_MAX_FDS; i++) {
        if (table->files[i])
            continue;
        file_get(f);
        table->files[i] = f;
        table->flags[i] = cloexec ? FD_CLOEXEC : 0;
        result = (int)i;
        break;
    }

    spinlock_unlock_irqrestore(&table->lock, flags);
    return result;
}

int fd_dup_to(struct task *t, int oldfd, int newfd, bool cloexec)
{
    struct fd_table *table;
    struct file *old_file, *replaced;

    if (!t || !(table = t->fdtable) ||
        oldfd < 0 || newfd < 0 ||
        (u32)oldfd >= TASK_MAX_FDS || (u32)newfd >= TASK_MAX_FDS)
        return -EBADF;
    if (oldfd == newfd)
        return -EINVAL;

    u64 flags = spinlock_irqsave(&table->lock);
    old_file = table->files[oldfd];
    if (!old_file) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }

    file_get(old_file);
    replaced = table->files[newfd];
    table->files[newfd] = old_file;
    table->flags[newfd] = cloexec ? FD_CLOEXEC : 0;
    spinlock_unlock_irqrestore(&table->lock, flags);

    if (replaced)
        file_put(replaced);
    return newfd;
}

void fd_close_on_exec(struct task *t)
{
    struct fd_table *table = t ? t->fdtable : NULL;

    if (!table)
        return;

    for (u32 i = 0; i < TASK_MAX_FDS; i++) {
        struct file *f;
        u64 flags = spinlock_irqsave(&table->lock);

        f = table->files[i];
        if (!f || !(table->flags[i] & FD_CLOEXEC)) {
            spinlock_unlock_irqrestore(&table->lock, flags);
            continue;
        }
        table->files[i] = NULL;
        table->flags[i] = 0;
        spinlock_unlock_irqrestore(&table->lock, flags);

        file_put(f);
    }
}

void fd_table_close_all(struct task *t)
{
    struct fd_table *table = t ? t->fdtable : NULL;

    if (!table)
        return;

    for (u32 i = 0; i < TASK_MAX_FDS; i++) {
        struct file *f;
        u64 flags = spinlock_irqsave(&table->lock);

        f = table->files[i];
        table->files[i] = NULL;
        table->flags[i] = 0;
        spinlock_unlock_irqrestore(&table->lock, flags);

        if (f)
            file_put(f);
    }
}

/* --------------------------------------------------------------- console ---- */

/*
 * The console file. read() and write() both go to the tty, which is the only
 * character device that exists; there is no filesystem underneath, so this is
 * the entire content of fds 0, 1 and 2 for every process in the system.
 *
 * The names are prefixed because console.h already owns `console_write` and a
 * file operation with the same name would be a redefinition, not an overload.
 */
static ssize_t cons_file_read(struct file *f, void *buf, size_t count)
{
    bool block = (f->f_flags & O_NONBLOCK) == 0;

    /* The buffer here is already a kernel bounce buffer: the caller copied
     * out of user space into it. tty_read never sees a user address. */
    /* Returns the byte count, not a success flag. A bool here silently
     * truncates every userspace read(0, ...) to a single byte. */
    return (ssize_t)tty_read((char *)buf, count, block);
}

static ssize_t cons_file_write(struct file *f, const void *buf, size_t count)
{
    UNUSED(f);
    tty_write((const char *)buf, count);
    return (ssize_t)count;
}

static long cons_file_ioctl(struct file *f, unsigned long request, void *arg)
{
    UNUSED(f);

    switch (request) {
    case TIOCGWINSZ: {
        struct winsize ws;
        long rc;

        ws.ws_row = (uint16_t)console_rows();
        ws.ws_col = (uint16_t)console_columns();
        ws.ws_xpixel = 0;
        ws.ws_ypixel = 0;
        /* The caller's buffer is a user pointer: it is copied out, not
         * written, like every other boundary crossing. ioctl returns 0
         * on success, not a byte count. */
        rc = copy_to_user((u64)arg, &ws, sizeof(ws));
        return rc < 0 ? rc : 0;
    }
    case TCGETS: {
        struct termios t;
        long rc;

        tty_termios_get(&t);
        rc = copy_to_user((u64)arg, &t, sizeof(t));
        return rc < 0 ? rc : 0;
    }
    case TCSETS:
    case TCSETSW:
    case TCSETSF: {
        /* TCSETSW waits for output to drain. The console writes
         * synchronously, so there is nothing queued to wait for. TCSETSF
         * also discards unread input. */
        struct termios t;

        if (copy_from_user(&t, (u64)arg, sizeof(t)) < 0)
            return -EFAULT;
        tty_termios_set(&t, request == TCSETSF);
        return 0;
    }
    default:
        break;
    }
    return -ENOTTY;
}

static int cons_file_release(struct file *f)
{
    UNUSED(f);
    return 0;
}

static u16 console_poll_op(struct file *f, u16 events)
{
    u16 revents = 0;

    (void)f;
    if ((events & POLLIN) && tty_readable() > 0)
        revents |= POLLIN;
    /* Writes never block: tty_write buffers what fits and drains at once. */
    if (events & POLLOUT)
        revents |= POLLOUT;
    return revents;
}

static int console_stat_op(struct file *f, struct kstat *st)
{
    (void)f;
    memset(st, 0, sizeof(*st));
    st->mode = 0020000u | 0666u;    /* S_IFCHR | rw-rw-rw- */
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    /* A terminal has no length. Reporting 0 is what makes isatty() and the
     * stdio size checks behave. */
    st->size = 0;
    return 0;
}

static const struct file_ops console_ops = {
    .read = cons_file_read,
    .write = cons_file_write,
    .ioctl = cons_file_ioctl,
    .poll = console_poll_op,
    .stat = console_stat_op,
    .release = cons_file_release,
};


struct file *console_file_create(void)
{
    return file_alloc(&console_ops, NULL, O_RDWR);
}

/* ------------------------------------------------------------------ fds ----- */

int fd_install(struct task *t, struct file *f)
{
    if (!t->fds)
        return -EMFILE;

    for (u32 i = 0; i < t->fd_count; i++) {
        if (t->fds[i])
            continue;
        t->fds[i] = f;
        t->fd_flags[i] = 0;
        return (int)i;
    }
    return -EMFILE;
}

struct file *fd_lookup(struct task *t, int fd)
{
    if (fd < 0 || (u32)fd >= t->fd_count || !t->fds)
        return NULL;
    return t->fds[fd];
}

int fd_close(struct task *t, int fd)
{
    if (fd < 0 || (u32)fd >= t->fd_count || !t->fds)
        return -EBADF;
    if (!t->fds[fd])
        return -EBADF;

    struct file *f = t->fds[fd];

    t->fds[fd] = NULL;
    t->fd_flags[fd] = 0;
    file_put(f);
    return 0;
}

void fd_close_on_exec(struct task *t)
{
    if (!t->fds)
        return;
    for (u32 i = 0; i < t->fd_count; i++) {
        if (!t->fds[i] || !(t->fd_flags[i] & FD_CLOEXEC))
            continue;
        file_put(t->fds[i]);
        t->fds[i] = NULL;
        t->fd_flags[i] = 0;
    }
}

void fd_table_close_all(struct task *t)
{
    if (!t->fds)
        return;
    for (u32 i = 0; i < t->fd_count; i++) {
        if (!t->fds[i])
            continue;
        file_put(t->fds[i]);
        t->fds[i] = NULL;
        t->fd_flags[i] = 0;
    }
}
