/*
 * file.c — file objects, the console file, and the per-process descriptor
 * table.
 *
 * A `struct file` is a reference-counted open object with an operations table, and
 * a task holds an array of pointers to them. The console is exposed as fds 0/1/2
 * for every process. Files on a filesystem come from fs/, and pipes and the event
 * descriptors from their own files next to this one.
 *
 * Kept separate from the process lifecycle: descriptor and file lifetimes are
 * a reusable component, while fork/exec/wait are process policy.
 */
#include <stdbool.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <kstring.h>
#include <limits.h>
#include <task.h>
#include <poll.h>
#include <module.h>
#include <process.h>
#include <vmm.h>
#include <uapi/syscall.h>
#include <uapi/errno.h>

/* ---------------------------------------------------------------- files ----- */

static spinlock_t file_lock = SPINLOCK_INIT;
static struct list_head file_list = LIST_HEAD_INIT(file_list);

struct file *file_alloc(const struct file_ops *ops, void *private, u32 flags)
{
    struct file *f = kmalloc_zeroed(sizeof(*f));

    if (!f)
        return NULL;
    if (ops && !module_get(ops->owner)) {
        kfree(f, sizeof(*f));
        return NULL;
    }

    f->ops = ops;
    f->private = private;
    f->f_flags = flags;
    f->f_pos = 0;
    spinlock_init(&f->pos_lock);
    refcount_set(&f->refs, 1);
    /* A synthetic inode number, for files that no filesystem gives one. It only
     * has to be stable and distinct per open object, which the address is. */
    f->ino = (u32)(((u64)f >> 4) & 0xffffff);
    list_init(&f->all_node);
    list_init(&f->watchers);

    u64 flags_saved = spinlock_irqsave(&file_lock);

    list_add_tail(&f->all_node, &file_list);
    spinlock_unlock_irqrestore(&file_lock, flags_saved);
    return f;
}
EXPORT_SYMBOL(file_alloc);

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

    if (!list_empty(&f->watchers))
        epoll_forget_file(f);
    if (f->ops && f->ops->release)
        f->ops->release(f);
    if (f->ops)
        module_put(f->ops->owner);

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

struct fd_table *fd_table_swap(struct task *t, struct fd_table *table)
{
    u64 flags = spinlock_irqsave(&task_all_lock);
    struct fd_table *old = t->fdtable;

    t->fdtable = table;
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return old;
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
        fd_table_put(fd_table_swap(child, source));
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

    fd_table_put(fd_table_swap(child, replacement));
    return 0;
}

/* New descriptors are below this. Those above it from before the limit stay open. */
static u32 fd_limit(const struct task *t)
{
    return (u32)MIN(limit_of(t, RLIMIT_NOFILE), (u64)TASK_MAX_FDS);
}

int fd_install(struct task *t, struct file *f, u8 fd_flags)
{
    struct fd_table *table;
    int result = -EMFILE;

    if (!t || !f || !(table = t->fdtable))
        return -EMFILE;

    u64 flags = spinlock_irqsave(&table->lock);
    for (u32 i = 0; i < fd_limit(t); i++) {
        if (table->files[i])
            continue;
        table->files[i] = f; /* transfers the caller's reference */
        table->flags[i] = fd_flags;
        result = (int)i;
        break;
    }
    spinlock_unlock_irqrestore(&table->lock, flags);
    return result;
}

long fd_create(const struct file_ops *ops, void *private, u32 flags)
{
    struct file *f = file_alloc(ops, private, flags & ~(u32)O_CLOEXEC);
    int fd;

    if (!f) {
        struct file unopened = { .ops = ops, .private = private };

        ops->release(&unopened);
        return -ENOMEM;
    }
    fd = fd_install(current_task(), f, flags & O_CLOEXEC ? FD_CLOEXEC : 0);
    if (fd < 0)
        file_put(f);
    return fd;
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

struct file *fd_get_of(struct task *t, int fd)
{
    struct fd_table *table;
    struct file *f = NULL;
    u64 flags = spinlock_irqsave(&task_all_lock);

    table = t->fdtable;
    fd_table_get(table);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    if (table && fd >= 0 && (u32)fd < TASK_MAX_FDS) {
        flags = spinlock_irqsave(&table->lock);
        f = table->files[fd];
        if (f)
            file_get(f);
        spinlock_unlock_irqrestore(&table->lock, flags);
    }
    fd_table_put(table);
    return f;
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
        oldfd < 0 || (u32)oldfd >= TASK_MAX_FDS)
        return -EBADF;
    if (minfd < 0 || (u32)minfd >= fd_limit(t))
        return -EINVAL;

    u64 flags = spinlock_irqsave(&table->lock);
    struct file *f = table->files[oldfd];

    if (!f) {
        spinlock_unlock_irqrestore(&table->lock, flags);
        return -EBADF;
    }

    result = -EMFILE;
    for (u32 i = (u32)minfd; i < fd_limit(t); i++) {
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
        (u32)oldfd >= TASK_MAX_FDS || (u32)newfd >= fd_limit(t))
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

