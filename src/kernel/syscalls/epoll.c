/*
 * epoll.c - epoll(7): waiting for many files without looking at each of them.
 *
 * An instance has an item for every descriptor that was added. The item stays on the
 * wait queue of its file, and a wakeup puts it on the instance's ready list. So
 * epoll_wait(2) only looks at files that something happened to. It asks each one what
 * it is ready for, and keeps a level-triggered item that was ready on the list, to be
 * looked at again next time. An edge-triggered one comes back with the next wakeup.
 *
 * An item belongs to an open file and a descriptor number. It goes away when the last
 * descriptor of that file is closed.
 *
 * Locks: epoll_lock guards all items and which instance and file they are on. It is
 * taken before every other lock here, and never from a wake function. ready_lock
 * guards an instance's ready list, which wake functions do change, maybe in an
 * interrupt handler. No other lock is taken under it.
 */
#include <types.h>
#include <io.h>
#include <kstring.h>
#include <ktime.h>
#include <list.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <spinlock.h>
#include <syscall.h>
#include <task.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

/* The most events one epoll_wait(2) returns. It may ask for more. */
#define EPOLL_BATCH 256

/* How deep instances can watch each other. */
#define EPOLL_MAX_NESTING 5

/* The bits of epoll_event.events that are not about readiness. */
#define EPOLL_FLAGS (EPOLLET | EPOLLONESHOT | EPOLLWAKEUP | EPOLLEXCLUSIVE)

struct epoll {
    struct file *file;                  /* the open file of this instance */
    struct list_head items;
    spinlock_t ready_lock;
    struct list_head ready;
    u32 ready_count;
    struct wait_queue changed;          /* an item was added to `ready` */
};

struct epoll_item {
    struct epoll *ep;
    struct file *file;
    int fd;
    struct epoll_event want;            /* events is 0 after EPOLLONESHOT */
    struct list_head ep_node;           /* on ep->items */
    struct list_head file_node;         /* on file->watchers */
    struct list_head ready_node;        /* on ep->ready, if is_ready */
    bool is_ready;
    struct wait_entry wait;             /* on the file's wait queue */
};

struct epoll_registration {
    struct poll_table table;
    struct epoll_item *item;
};

static spinlock_t epoll_lock = SPINLOCK_INIT;
static const struct file_ops epoll_ops;

/* ------------------------------------------------------- the ready list ---- */

static void ready_push(struct epoll_item *item)
{
    struct epoll *ep = item->ep;
    u64 flags = spinlock_irqsave(&ep->ready_lock);

    if (!item->is_ready) {
        item->is_ready = true;
        list_add_tail(&item->ready_node, &ep->ready);
        ep->ready_count++;
    }
    spinlock_unlock_irqrestore(&ep->ready_lock, flags);
}

static void ready_remove_locked(struct epoll_item *item)
{
    if (!item->is_ready)
        return;
    item->is_ready = false;
    list_del_init(&item->ready_node);
    item->ep->ready_count--;
}

static struct epoll_item *ready_pop(struct epoll *ep)
{
    struct epoll_item *item = NULL;
    u64 flags = spinlock_irqsave(&ep->ready_lock);

    if (!list_empty(&ep->ready)) {
        item = list_entry(ep->ready.next, struct epoll_item, ready_node);
        ready_remove_locked(item);
    }
    spinlock_unlock_irqrestore(&ep->ready_lock, flags);
    return item;
}

static void item_woken(struct wait_entry *entry)
{
    struct epoll_item *item = list_entry(entry, struct epoll_item, wait);

    ready_push(item);
    wait_queue_wake(&item->ep->changed);
}

static void item_register(struct poll_table *table, struct wait_queue *q)
{
    struct epoll_registration *reg =
        list_entry(table, struct epoll_registration, table);

    wait_queue_add(q, &reg->item->wait, item_woken);
}

/* ----------------------------------------------------------- looking ------- */

static u32 instance_poll_locked(struct epoll *ep);

/* What the program wants to know and is true now. */
static u32 item_poll_locked(struct epoll_item *item, struct poll_table *table)
{
    u32 wanted = item->want.events & ~EPOLL_FLAGS;
    u32 ready;

    if (item->file->ops == &epoll_ops) {
        struct epoll *inner = item->file->private;

        poll_wait(table, &inner->changed);
        ready = instance_poll_locked(inner);
    } else {
        ready = file_poll(item->file, table);
    }
    return wanted ? ready & (wanted | POLL_ALWAYS) : 0;
}

/* An instance is readable while epoll_wait(2) would return something. */
static u32 instance_poll_locked(struct epoll *ep)
{
    for (u32 left = ep->ready_count; left; left--) {
        struct epoll_item *item = ready_pop(ep);

        if (!item)
            break;
        if (item_poll_locked(item, NULL)) {
            ready_push(item);
            return POLL_READABLE;
        }
    }
    return 0;
}

/* Fill `out` from the ready list. Returns how many events there are. */
static int collect_locked(struct epoll *ep, struct epoll_event *out, int max)
{
    int n = 0;

    /* Items that stay on the list go to its end: with more of them than fit in
     * `out`, each gets its turn. */
    for (u32 left = ep->ready_count; left && n < max; left--) {
        struct epoll_item *item = ready_pop(ep);
        u32 ready;

        if (!item)
            break;
        ready = item_poll_locked(item, NULL);
        if (!ready)
            continue;
        out[n].events = ready;
        out[n++].data = item->want.data;
        if (item->want.events & EPOLLONESHOT)
            item->want.events = 0;
        else if (!(item->want.events & EPOLLET))
            ready_push(item);
    }
    return n;
}

/* ------------------------------------------------------------- items ------- */

static struct epoll_item *item_find_locked(struct epoll *ep, struct file *f,
                                           int fd)
{
    struct epoll_item *item;

    list_for_each_entry(item, &ep->items, ep_node)
        if (item->file == f && item->fd == fd)
            return item;
    return NULL;
}

static void item_free_locked(struct epoll_item *item)
{
    struct epoll *ep = item->ep;
    u64 flags;

    wait_queue_remove(&item->wait);
    flags = spinlock_irqsave(&ep->ready_lock);
    ready_remove_locked(item);
    spinlock_unlock_irqrestore(&ep->ready_lock, flags);
    list_del(&item->ep_node);
    list_del(&item->file_node);
    kfree(item, sizeof(*item));
}

void epoll_forget_file(struct file *f)
{
    struct epoll_item *item, *next;

    spinlock_acquire(&epoll_lock);
    list_for_each_entry_safe(item, next, &f->watchers, file_node)
        item_free_locked(item);
    spinlock_release(&epoll_lock);
}

/* How many levels of instances there are from `ep` down, or up, itself included.
 * Down gives more than EPOLL_MAX_NESTING if it comes across `avoid`. */
static int levels_down_locked(struct epoll *ep, const struct epoll *avoid)
{
    struct epoll_item *item;
    int deepest = 0;

    if (ep == avoid)
        return EPOLL_MAX_NESTING + 1;
    list_for_each_entry(item, &ep->items, ep_node)
        if (item->file->ops == &epoll_ops)
            deepest = MAX(deepest,
                          levels_down_locked(item->file->private, avoid));
    return deepest + 1;
}

static int levels_up_locked(struct epoll *ep)
{
    struct epoll_item *item;
    int highest = 0;

    list_for_each_entry(item, &ep->file->watchers, file_node)
        highest = MAX(highest, levels_up_locked(item->ep));
    return highest + 1;
}

/* Look at a new or changed item, which may be ready already. */
static bool item_check_locked(struct epoll_item *item, struct poll_table *table)
{
    bool ready = item_poll_locked(item, table) != 0;

    if (ready)
        ready_push(item);
    return ready;
}

/* ------------------------------------------------------- the descriptor ---- */

static u32 epoll_poll_op(struct file *f, struct poll_table *table)
{
    struct epoll *ep = f->private;
    u32 ready;

    poll_wait(table, &ep->changed);
    spinlock_acquire(&epoll_lock);
    ready = instance_poll_locked(ep);
    spinlock_release(&epoll_lock);
    return ready;
}

static int epoll_release(struct file *f)
{
    struct epoll *ep = f->private;
    struct epoll_item *item, *next;

    spinlock_acquire(&epoll_lock);
    list_for_each_entry_safe(item, next, &ep->items, ep_node)
        item_free_locked(item);
    spinlock_release(&epoll_lock);
    kfree(ep, sizeof(*ep));
    return 0;
}

static const struct file_ops epoll_ops = {
    .name = "eventpoll",
    .poll = epoll_poll_op,
    .release = epoll_release,
};

/* The file of an epoll descriptor, with a reference. NULL and an error if it is
 * something else. */
static struct file *epoll_get(int fd, long *error)
{
    struct file *f = fd_get(current_task(), fd);

    if (!f) {
        *error = -EBADF;
        return NULL;
    }
    if (f->ops != &epoll_ops) {
        file_put(f);
        *error = -EINVAL;
        return NULL;
    }
    return f;
}

/* ------------------------------------------------------- system calls ------ */

long sc_epoll_create1(struct syscall_regs *r)
{
    u32 flags = (u32)arg0(r);
    struct epoll *ep;
    struct file *f;
    int fd;

    if (flags & ~(u32)EPOLL_CLOEXEC)
        return -EINVAL;
    ep = kmalloc_zeroed(sizeof(*ep));
    if (!ep)
        return -ENOMEM;
    list_init(&ep->items);
    spinlock_init(&ep->ready_lock);
    list_init(&ep->ready);
    wait_queue_init(&ep->changed);

    /* Not fd_create(): the instance has to know its file before anyone else can
     * use the descriptor. */
    f = file_alloc(&epoll_ops, ep, O_RDWR);
    if (!f) {
        kfree(ep, sizeof(*ep));
        return -ENOMEM;
    }
    ep->file = f;
    fd = fd_install(current_task(), f, flags & EPOLL_CLOEXEC ? FD_CLOEXEC : 0);
    if (fd < 0)
        file_put(f);
    return fd;
}

/* EPOLL_CTL_ADD. Takes over `item` if it returns 0. */
static long epoll_add_locked(struct epoll *ep, struct epoll_item *item,
                             bool *ready)
{
    struct epoll_registration reg = { { item_register }, item };
    struct file *f = item->file;

    if (item_find_locked(ep, f, item->fd))
        return -EEXIST;
    if (f->ops == &epoll_ops &&
        levels_down_locked(f->private, ep) + levels_up_locked(ep) >
            EPOLL_MAX_NESTING)
        return -ELOOP;
    list_add_tail(&item->ep_node, &ep->items);
    list_add_tail(&item->file_node, &f->watchers);
    *ready = item_check_locked(item, &reg.table);
    return 0;
}

static long epoll_change(struct epoll *ep, int op, struct file *f, int fd,
                         const struct epoll_event *want)
{
    struct epoll_item *item, *new_item = NULL;
    bool ready = false;
    long rc = 0;

    if (op == EPOLL_CTL_ADD) {
        new_item = kmalloc_zeroed(sizeof(*new_item));
        if (!new_item)
            return -ENOMEM;
        new_item->ep = ep;
        new_item->file = f;
        new_item->fd = fd;
        new_item->want = *want;
    }

    spinlock_acquire(&epoll_lock);
    if (op == EPOLL_CTL_ADD) {
        rc = epoll_add_locked(ep, new_item, &ready);
    } else if (!(item = item_find_locked(ep, f, fd))) {
        rc = -ENOENT;
    } else if (op == EPOLL_CTL_MOD) {
        item->want = *want;
        ready = item_check_locked(item, NULL);
    } else {
        item_free_locked(item);
    }
    spinlock_release(&epoll_lock);

    if (rc < 0 && new_item)
        kfree(new_item, sizeof(*new_item));
    if (ready)
        wait_queue_wake(&ep->changed);
    return rc;
}

long sc_epoll_ctl(struct syscall_regs *r)
{
    int op = (int)(s32)arg1(r);
    int fd = (int)(s32)arg2(r);
    struct epoll_event want = { 0 };
    struct file *epf, *f;
    long rc = 0;

    if (op != EPOLL_CTL_ADD && op != EPOLL_CTL_MOD && op != EPOLL_CTL_DEL)
        return -EINVAL;
    if (op != EPOLL_CTL_DEL &&
        copy_from_user(&want, arg3(r), sizeof(want)) < 0)
        return -EFAULT;

    epf = epoll_get((s32)arg0(r), &rc);
    if (!epf)
        return rc;
    f = fd_get(current_task(), fd);
    if (!f)
        rc = -EBADF;
    else if (f == epf)
        rc = -EINVAL;
    else if (!f->ops->poll)
        rc = -EPERM;            /* always ready, for example a regular file */
    else
        rc = epoll_change(epf->private, op, f, fd, &want);
    if (f)
        file_put(f);
    file_put(epf);
    return rc;
}

/* Returns the number of events, 0 at the deadline, or -EINTR. */
static long wait_for_events(struct epoll *ep, struct epoll_event *out, int max,
                            u64 deadline)
{
    struct waiter_entry entry;
    struct waiter waiter;
    long n;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &ep->changed);
    for (;;) {
        waiter_reset(&waiter);
        spinlock_acquire(&epoll_lock);
        n = collect_locked(ep, out, max);
        spinlock_release(&epoll_lock);
        if (n || ktime_mono_ns() >= deadline)
            break;
        if (signal_interrupted()) {
            n = -EINTR;
            break;
        }
        waiter_sleep(&waiter, deadline);
    }
    wait_queue_remove(&entry.entry);
    return n;
}

static long do_epoll_wait(struct syscall_regs *r)
{
    int max = (int)(s32)arg2(r);
    struct epoll_event *out;
    struct file *epf;
    size_t bytes;
    long rc = 0;

    if (max <= 0)
        return -EINVAL;
    max = MIN(max, EPOLL_BATCH);
    bytes = (size_t)max * sizeof(*out);
    epf = epoll_get((s32)arg0(r), &rc);
    if (!epf)
        return rc;
    out = kmalloc(bytes);
    if (!out) {
        file_put(epf);
        return -ENOMEM;
    }
    rc = wait_for_events(epf->private, out, max,
                         poll_deadline_from_ms((s32)arg3(r)));
    if (rc > 0 && copy_to_user(arg1(r), out, (size_t)rc * sizeof(*out)) < 0)
        rc = -EFAULT;
    kfree(out, bytes);
    file_put(epf);
    return rc;
}

long sc_epoll_wait(struct syscall_regs *r)
{
    return do_epoll_wait(r);
}

long sc_epoll_pwait(struct syscall_regs *r)
{
    long rc = signal_wait_mask_begin(arg4(r), arg5(r));

    return rc < 0 ? rc : signal_wait_mask_end(do_epoll_wait(r));
}
