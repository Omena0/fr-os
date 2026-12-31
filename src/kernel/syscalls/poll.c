/*
 * poll.c - poll(2), ppoll(2), select(2) and pselect(2).
 *
 * All four are poll_files() with a different way of saying what to wait for. The
 * caller sleeps on the wait queue of every file at once, and looks at all of them
 * again when one is woken. epoll.c is for programs with too many files for that.
 */
#include <types.h>
#include <io.h>
#include <kstring.h>
#include <ktime.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <task.h>
#include <uapi/errno.h>
#include "syscalls.h"

#define POLL_MAX_FDS 1024

u32 file_poll(struct file *f, struct poll_table *table)
{
    if (!f->ops || !f->ops->poll)
        return POLL_READABLE | POLL_WRITABLE;
    return f->ops->poll(f, table);
}

/* One file that a task waits for. */
struct poll_slot {
    struct file *file;          /* NULL if there is no such descriptor */
    struct waiter_entry entry;
};

struct poll_registration {
    struct poll_table table;
    struct waiter *waiter;
    struct waiter_entry *entry;
};

static void poll_register(struct poll_table *table, struct wait_queue *q)
{
    struct poll_registration *reg =
        list_entry(table, struct poll_registration, table);

    waiter_add(reg->waiter, reg->entry, q);
}

static void set_revents(struct pollfd *p, struct file *f,
                        struct poll_table *table)
{
    if (p->fd < 0)
        p->revents = 0;
    else if (!f)
        p->revents = POLLNVAL;
    else
        p->revents = (short)(file_poll(f, table) &
                             ((u16)p->events | POLL_ALWAYS));
}

static long count_ready(const struct pollfd *fds, u32 n)
{
    long ready = 0;

    for (u32 i = 0; i < n; i++)
        ready += fds[i].revents != 0;
    return ready;
}

/* Look at every descriptor once, without waiting. */
static long poll_once(struct pollfd *fds, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        struct file *f = fd_get(current_task(), fds[i].fd);

        set_revents(&fds[i], f, NULL);
        if (f)
            file_put(f);
    }
    return count_ready(fds, n);
}

/*
 * Wait until one of the descriptors is ready, and fill in every revents. Returns
 * how many are ready, 0 at the deadline, or -EINTR.
 */
static long poll_files(struct pollfd *fds, u32 n, u64 deadline)
{
    struct poll_slot *slots = NULL;
    struct waiter waiter;
    long rc = poll_once(fds, n);

    if (rc || ktime_mono_ns() >= deadline)
        return rc;
    if (n && !(slots = kmalloc_zeroed(n * sizeof(*slots))))
        return -ENOMEM;

    waiter_init(&waiter);
    for (u32 i = 0; i < n; i++) {
        struct poll_registration reg = {
            .table.add = poll_register,
            .waiter = &waiter,
            .entry = &slots[i].entry,
        };

        slots[i].file = fd_get(current_task(), fds[i].fd);
        set_revents(&fds[i], slots[i].file, &reg.table);
    }

    while ((rc = count_ready(fds, n)) == 0 && ktime_mono_ns() < deadline) {
        if (signal_interrupted()) {
            rc = -EINTR;
            break;
        }
        waiter_sleep(&waiter, deadline);
        waiter_reset(&waiter);
        for (u32 i = 0; i < n; i++)
            set_revents(&fds[i], slots[i].file, NULL);
    }

    for (u32 i = 0; i < n; i++) {
        wait_queue_remove(&slots[i].entry.entry);
        if (slots[i].file)
            file_put(slots[i].file);
    }
    if (slots)
        kfree(slots, n * sizeof(*slots));
    return rc;
}

u64 poll_deadline_from_ms(s32 ms)
{
    return ms < 0 ? WAIT_FOREVER : ktime_deadline((u64)ms * 1000000ULL);
}

long poll_deadline_from_user(u64 utimespec, u64 *deadline)
{
    struct timespec ts;
    u64 ns;

    *deadline = WAIT_FOREVER;
    if (!utimespec)
        return 0;
    if (copy_from_user(&ts, utimespec, sizeof(ts)) < 0)
        return -EFAULT;
    if (!timespec_to_ns(&ts, &ns))
        return -EINVAL;
    *deadline = ktime_deadline(ns);
    return 0;
}

/* -------------------------------------------------------- poll and ppoll ---- */

static long do_poll(u64 ufds, u64 nfds, u64 deadline)
{
    size_t bytes = nfds * sizeof(struct pollfd);
    struct pollfd *fds = NULL;
    long rc;

    if (nfds && !(fds = kmalloc(bytes)))
        return -ENOMEM;
    if (nfds && copy_from_user(fds, ufds, bytes) < 0)
        rc = -EFAULT;
    else
        rc = poll_files(fds, (u32)nfds, deadline);
    if (nfds && rc >= 0 && copy_to_user(ufds, fds, bytes) < 0)
        rc = -EFAULT;
    if (fds)
        kfree(fds, bytes);
    return rc;
}

long sc_poll(struct syscall_regs *r)
{
    if (arg1(r) > POLL_MAX_FDS)
        return -EINVAL;
    return do_poll(arg0(r), arg1(r), poll_deadline_from_ms((s32)arg2(r)));
}

long sc_ppoll(struct syscall_regs *r)
{
    u64 deadline;
    long rc;

    if (arg1(r) > POLL_MAX_FDS)
        return -EINVAL;
    rc = poll_deadline_from_user(arg2(r), &deadline);
    if (rc == 0)
        rc = signal_wait_mask_begin(arg3(r), arg4(r));
    if (rc < 0)
        return rc;
    return signal_wait_mask_end(do_poll(arg0(r), arg1(r), deadline));
}

/* ----------------------------------------------------- select and pselect ---- */

/* What makes a descriptor count as ready in each of the three sets. */
static const u32 select_ready[3] = {
    POLL_READABLE | POLLHUP | POLLERR,
    POLL_WRITABLE | POLLERR,
    POLLPRI,
};
static const u16 select_events[3] = { POLL_READABLE, POLL_WRITABLE, POLLPRI };

static bool fds_sets_wanted(const fd_set sets[3], int fd, u16 *events)
{
    *events = 0;
    for (int s = 0; s < 3; s++)
        if (FD_ISSET(fd, &sets[s]))
            *events |= select_events[s];
    return *events != 0;
}

/* Replace the sets by what is ready in them. Returns how many bits are set. */
static long select_result(fd_set sets[3], const struct pollfd *fds, u32 n)
{
    long bits = 0;

    for (u32 i = 0; i < n; i++) {
        for (int s = 0; s < 3; s++) {
            if (!FD_ISSET(fds[i].fd, &sets[s]))
                continue;
            if ((u16)fds[i].revents & select_ready[s])
                bits++;
            else
                FD_CLR(fds[i].fd, &sets[s]);
        }
    }
    return bits;
}

static long do_select(int nfds, const u64 usets[3], u64 deadline)
{
    fd_set sets[3];
    struct pollfd *fds = NULL;
    size_t bytes = (size_t)nfds * sizeof(*fds);
    u32 n = 0;
    long rc;

    memset(sets, 0, sizeof(sets));
    for (int s = 0; s < 3; s++)
        if (usets[s] && copy_from_user(&sets[s], usets[s], sizeof(fd_set)) < 0)
            return -EFAULT;
    if (nfds && !(fds = kmalloc_zeroed(bytes)))
        return -ENOMEM;

    for (int fd = 0; fd < nfds; fd++) {
        u16 events;

        if (fds_sets_wanted(sets, fd, &events))
            fds[n++] = (struct pollfd){ .fd = fd, .events = (short)events };
    }
    /* Bits past nfds are not looked at, and are clear in the result. */
    for (int fd = nfds; fd < FD_SETSIZE; fd++)
        for (int s = 0; s < 3; s++)
            FD_CLR(fd, &sets[s]);

    rc = poll_files(fds, n, deadline);
    for (u32 i = 0; i < n && rc > 0; i++)
        if (fds[i].revents & POLLNVAL)
            rc = -EBADF;
    if (rc >= 0)
        rc = select_result(sets, fds, n);
    if (fds)
        kfree(fds, bytes);

    for (int s = 0; s < 3 && rc >= 0; s++)
        if (usets[s] && copy_to_user(usets[s], &sets[s], sizeof(fd_set)) < 0)
            rc = -EFAULT;
    return rc;
}

static bool select_nfds_ok(u64 nfds)
{
    return (s32)nfds >= 0 && (s32)nfds <= FD_SETSIZE;
}

long sc_select(struct syscall_regs *r)
{
    const u64 usets[3] = { arg1(r), arg2(r), arg3(r) };
    u64 deadline = WAIT_FOREVER;

    if (!select_nfds_ok(arg0(r)))
        return -EINVAL;
    if (arg4(r)) {
        struct timeval tv;
        u64 ns;

        if (copy_from_user(&tv, arg4(r), sizeof(tv)) < 0)
            return -EFAULT;
        if (!timeval_to_ns(&tv, &ns))
            return -EINVAL;
        deadline = ktime_deadline(ns);
    }
    return do_select((s32)arg0(r), usets, deadline);
}

long sc_pselect(struct syscall_regs *r)
{
    const u64 usets[3] = { arg1(r), arg2(r), arg3(r) };
    u64 deadline;
    long rc;

    if (!select_nfds_ok(arg0(r)))
        return -EINVAL;
    rc = poll_deadline_from_user(arg4(r), &deadline);
    if (rc == 0)
        rc = signal_wait_mask_begin(arg5(r), sizeof(sigset_t));
    if (rc < 0)
        return rc;
    return signal_wait_mask_end(do_select((s32)arg0(r), usets, deadline));
}
