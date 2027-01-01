/*
 * tty.c - terminals: the open file, its ioctls, and moving bytes between programs
 * and the driver. The line discipline is in ldisc.c, sessions are in session.c.
 */
#include <kstring.h>
#include <ktime.h>
#include <poll.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <tty.h>
#include <vfs.h>
#include <uapi/errno.h>
#include "internal.h"
#include "ldisc.h"

/* Output processed in one go, with interrupts off. */
#define WRITE_CHUNK 128

/* VTIME counts tenths of a second. */
#define VTIME_NS 100000000ULL

static struct list_head all_ttys = LIST_HEAD_INIT(all_ttys);
static spinlock_t all_ttys_lock;

/* ------------------------------------------------------------- lifetime ------ */

static const struct termios default_termios = {
    .c_iflag = ICRNL | IXON | IMAXBEL | IUTF8,
    .c_oflag = OPOST | ONLCR,
    .c_cflag = CS8 | CREAD | CLOCAL | B38400,
    .c_lflag = ISIG | ICANON | IEXTEN | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE,
    .c_cc = {
        [VINTR] = 0x03,         /* ^C */
        [VQUIT] = 0x1c,         /* ^\ */
        [VERASE] = 0x7f,
        [VKILL] = 0x15,         /* ^U */
        [VEOF] = 0x04,          /* ^D */
        [VMIN] = 1,
        [VSTART] = 0x11,        /* ^Q */
        [VSTOP] = 0x13,         /* ^S */
        [VSUSP] = 0x1a,         /* ^Z */
        [VREPRINT] = 0x12,      /* ^R */
        [VWERASE] = 0x17,       /* ^W */
        [VLNEXT] = 0x16,        /* ^V */
    },
};

void tty_setup(struct tty *tty, const struct tty_ops *ops, u32 rdev)
{
    u64 flags;

    memset(tty, 0, sizeof(*tty));
    tty->ops = ops;
    tty->rdev = rdev;
    tty->termios = default_termios;
    refcount_set(&tty->refs, 1);
    spinlock_init(&tty->lock);
    wait_queue_init(&tty->changed);

    flags = spinlock_irqsave(&all_ttys_lock);
    list_add_tail(&tty->node, &all_ttys);
    spinlock_unlock_irqrestore(&all_ttys_lock, flags);
}

void tty_get(struct tty *tty)
{
    refcount_inc(&tty->refs);
}

/* The last reference goes under the list's lock, so that tty_of_session() cannot
 * find a terminal that is being freed. */
void tty_put(struct tty *tty)
{
    u64 flags = spinlock_irqsave(&all_ttys_lock);
    bool last = refcount_dec_and_test(&tty->refs);

    if (last)
        list_del(&tty->node);
    spinlock_unlock_irqrestore(&all_ttys_lock, flags);
    if (last)
        tty->ops->free(tty);
}

struct tty *tty_of_session(u32 sid)
{
    struct tty *tty, *found = NULL;
    u64 flags;

    if (!sid)
        return NULL;
    flags = spinlock_irqsave(&all_ttys_lock);
    list_for_each_entry(tty, &all_ttys, node) {
        if (__atomic_load_n(&tty->session, __ATOMIC_ACQUIRE) == sid) {
            tty_get(tty);
            found = tty;
            break;
        }
    }
    spinlock_unlock_irqrestore(&all_ttys_lock, flags);
    return found;
}

/* ------------------------------------------------------------- input --------- */

size_t tty_receive(struct tty *tty, const u8 *buf, size_t count)
{
    size_t done = 0;
    bool full = false;

    while (done < count && !full) {
        u64 flags = spinlock_irqsave(&tty->lock);
        u32 group = tty->foreground;
        int sig = 0;

        while (done < count && !sig) {
            sig = ldisc_input(tty, buf[done], &full);
            if (full)
                break;
            done++;
        }
        spinlock_unlock_irqrestore(&tty->lock, flags);

        /* A signal can end or stop the writer that ^S has stopped, so it goes out
         * without the lock and before the rest of the input. */
        if (sig && group)
            signal_group(group, sig);
    }
    wait_queue_wake(&tty->changed);
    return done;
}

/* One look at the terminal for a read. Returns -EAGAIN if there is not enough yet;
 * *partial says that a read with VTIME has got its first byte. */
static ssize_t take_input(struct tty *tty, u8 *buf, size_t count)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    ssize_t n;

    if (tty->hung_up)
        n = 0;
    else if (ldisc_available(tty))
        n = (ssize_t)ldisc_take(tty, buf, count);
    else
        n = -EAGAIN;
    if (n >= 0 && tty->ops->input_taken && !tty->hung_up)
        tty->ops->input_taken(tty);
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return n;
}

/* When a read is allowed to return, in terms of the bytes it has. */
struct read_rule {
    size_t enough;      /* return with this many */
    u64 vtime;          /* or when this long has passed, in ns; 0 is never */
    bool from_start;    /* counted from the start, not from the last byte */
    bool canonical;
};

/*
 * Outside canonical mode, VMIN and VTIME decide when a read returns:
 *
 *   VMIN > 0, VTIME = 0   when VMIN bytes have arrived;
 *   VMIN > 0, VTIME > 0   the same, or when VTIME passes after a byte with no
 *                         other one. The timer starts at the first byte;
 *   VMIN = 0, VTIME > 0   at the first byte, or with 0 after VTIME;
 *   VMIN = 0, VTIME = 0   at once, with whatever is there.
 *
 * A read for fewer than VMIN bytes returns when it has what it asked for.
 */
static struct read_rule read_rule(struct tty *tty, size_t count)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    struct termios *t = &tty->termios;
    struct read_rule rule = { .canonical = t->c_lflag & ICANON, .enough = 1 };

    if (!rule.canonical) {
        rule.enough = MIN(count, (size_t)t->c_cc[VMIN]);
        rule.from_start = rule.enough == 0;
        rule.vtime = t->c_cc[VTIME] * VTIME_NS;
        if (rule.vtime && !rule.enough)
            rule.enough = 1;
    }
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return rule;
}

/* A signal ends the read with the bytes it has, or with -ERESTARTSYS if there are
 * none. Without `block` a read that would wait gives what it has, or -EAGAIN. */
static ssize_t tty_read(struct tty *tty, u8 *buf, size_t count, bool block)
{
    struct waiter_entry entry;
    struct waiter waiter;
    struct read_rule rule;
    u64 deadline = WAIT_FOREVER;
    size_t got = 0;
    ssize_t rc = tty_check_foreground(tty, SIGTTIN);

    if (rc < 0 || count == 0)
        return rc;

    rule = read_rule(tty, count);
    if (rule.vtime && rule.from_start)
        deadline = ktime_mono_ns() + rule.vtime;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &tty->changed);
    for (;;) {
        waiter_reset(&waiter);
        rc = take_input(tty, buf + got, count - got);
        if (rc >= 0) {
            got += (size_t)rc;
            if (rc == 0 || rule.canonical || got >= rule.enough)
                break;
            if (rule.vtime && !rule.from_start)
                deadline = ktime_mono_ns() + rule.vtime;
            continue;
        }
        if (rule.enough == 0 || ktime_mono_ns() >= deadline) {
            rc = 0;
            break;
        }
        if (!block)
            break;
        if (signal_interrupted()) {
            rc = -ERESTARTSYS;
            break;
        }
        waiter_sleep(&waiter, deadline);
    }
    wait_queue_remove(&entry.entry);
    return got ? (ssize_t)got : rc;
}

/* ------------------------------------------------------------- output -------- */

static ssize_t put_output(struct tty *tty, const u8 *buf, size_t count)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    ssize_t n;

    if (tty->hung_up)
        n = -EIO;
    else if (tty->stopped)
        n = 0;
    else
        n = (ssize_t)ldisc_output(tty, buf, MIN(count, (size_t)WRITE_CHUNK));
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return n ? n : -EAGAIN;
}

static bool stops_background_output(struct tty *tty)
{
    return __atomic_load_n(&tty->termios.c_lflag, __ATOMIC_RELAXED) & TOSTOP;
}

static ssize_t tty_write(struct tty *tty, const u8 *buf, size_t count, bool block)
{
    struct waiter_entry entry;
    struct waiter waiter;
    size_t done = 0;
    ssize_t rc = 0;

    if (stops_background_output(tty))
        rc = tty_check_foreground(tty, SIGTTOU);
    if (rc < 0)
        return rc;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &tty->changed);
    while (done < count) {
        waiter_reset(&waiter);
        rc = put_output(tty, buf + done, count - done);
        if (rc > 0) {
            done += (size_t)rc;
            continue;
        }
        if (rc != -EAGAIN || !block)
            break;
        if (signal_interrupted()) {
            rc = -ERESTARTSYS;
            break;
        }
        waiter_sleep(&waiter, WAIT_FOREVER);
    }
    wait_queue_remove(&entry.entry);
    return done ? (ssize_t)done : rc;
}

/* ------------------------------------------------------------- hang up ------- */

void tty_hang_up(struct tty *tty)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    u32 session = tty->session;

    tty->hung_up = true;
    ldisc_flush_input(tty);
    spinlock_unlock_irqrestore(&tty->lock, flags);

    tty_leave_session(tty, session);
    wait_queue_wake(&tty->changed);
}

/* ------------------------------------------------------------- ioctl --------- */

static long set_termios(struct tty *tty, unsigned long request, const void *arg)
{
    struct termios t;
    u64 flags;
    int rc;

    if (copy_from_user(&t, (u64)arg, sizeof(t)) < 0)
        return -EFAULT;
    rc = tty_check_foreground(tty, SIGTTOU);
    if (rc < 0)
        return rc;

    /* TCSETSW waits for output that is on its way to the device. write(2) has
     * handed all of it over when it returns, so there is none. */
    flags = spinlock_irqsave(&tty->lock);
    if (request == TCSETSF)
        ldisc_flush_input(tty);
    ldisc_set_termios(tty, &t);
    spinlock_unlock_irqrestore(&tty->lock, flags);

    /* The same input can be readable in one mode and not in the other. */
    wait_queue_wake(&tty->changed);
    return 0;
}

void tty_set_winsize(struct tty *tty, const struct winsize *ws)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    bool changed = memcmp(ws, &tty->winsize, sizeof(*ws)) != 0;
    u32 group = tty->foreground;

    tty->winsize = *ws;
    spinlock_unlock_irqrestore(&tty->lock, flags);
    if (changed && group)
        signal_group(group, SIGWINCH);
}

static long set_winsize(struct tty *tty, const void *arg)
{
    struct winsize ws;

    if (copy_from_user(&ws, (u64)arg, sizeof(ws)) < 0)
        return -EFAULT;
    tty_set_winsize(tty, &ws);
    return 0;
}

static long flush(struct tty *tty, long queue)
{
    u64 flags;
    int rc;

    if (queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH)
        return -EINVAL;
    rc = tty_check_foreground(tty, SIGTTOU);
    if (rc < 0 || queue == TCOFLUSH)
        return rc;
    flags = spinlock_irqsave(&tty->lock);
    ldisc_flush_input(tty);
    if (tty->ops->input_taken && !tty->hung_up)
        tty->ops->input_taken(tty);
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return 0;
}

static long flow(struct tty *tty, long action)
{
    int rc;
    u64 flags;
    u8 c = 0;

    if (action < TCOOFF || action > TCION)
        return -EINVAL;
    rc = tty_check_foreground(tty, SIGTTOU);
    if (rc < 0)
        return rc;

    flags = spinlock_irqsave(&tty->lock);
    if (action == TCOOFF || action == TCOON)
        tty->stopped = action == TCOOFF;
    else
        c = tty->termios.c_cc[action == TCIOFF ? VSTOP : VSTART];
    if (c != _POSIX_VDISABLE && !tty->hung_up && tty->ops->room(tty) > 0)
        tty->ops->write(tty, &c, 1);
    spinlock_unlock_irqrestore(&tty->lock, flags);
    wait_queue_wake(&tty->changed);
    return 0;
}

/* Type a byte. That is a way to run commands as whoever reads them, so it is for
 * the terminal's own session, and for root. */
static long type_byte(struct tty *tty, const void *arg)
{
    const struct task *me = current_task();
    u8 c;

    if (tty->session != me->sid && !capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (copy_from_user(&c, (u64)arg, sizeof(c)) < 0)
        return -EFAULT;
    tty_receive(tty, &c, 1);
    return 0;
}

static long give(void *to, const void *from, size_t size)
{
    return copy_to_user((u64)to, from, size) < 0 ? -EFAULT : 0;
}

long tty_ioctl(struct tty *tty, unsigned long request, void *arg)
{
    struct tty_state state = tty_state(tty);
    int value;

    if (state.hung_up)
        return -EIO;

    switch (request) {
    case TCGETS:
        return give(arg, &state.termios, sizeof(state.termios));
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        return set_termios(tty, request, arg);
    case TIOCGWINSZ:
        return give(arg, &state.winsize, sizeof(state.winsize));
    case TIOCSWINSZ:
        return set_winsize(tty, arg);
    case TCFLSH:
        return flush(tty, (long)arg);
    case TCXONC:
        return flow(tty, (long)arg);
    case FIONREAD:
        value = (int)state.available;
        return give(arg, &value, sizeof(value));
    case TIOCSTI:
        return type_byte(tty, arg);
    case TIOCGPGRP:
        value = (int)state.foreground;
        return give(arg, &value, sizeof(value));
    case TIOCGSID:
        if (!state.session)
            return -ENOTTY;
        value = (int)state.session;
        return give(arg, &value, sizeof(value));
    case TIOCSPGRP:
        if (copy_from_user(&value, (u64)arg, sizeof(value)) < 0)
            return -EFAULT;
        return tty_set_foreground(tty, value);
    case TIOCSCTTY:
        return tty_attach(tty);
    case TIOCNOTTY:
        return tty_detach(tty);
    default:
        return -ENOTTY;
    }
}

struct tty_state tty_state(struct tty *tty)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    struct tty_state state = {
        .termios = tty->termios,
        .winsize = tty->winsize,
        .session = tty->session,
        .foreground = tty->foreground,
        .available = ldisc_available(tty),
        .hung_up = tty->hung_up,
    };

    spinlock_unlock_irqrestore(&tty->lock, flags);
    return state;
}

/* ------------------------------------------------------------- the file ------ */

static bool may_block(const struct file *f)
{
    return !(__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK);
}

static ssize_t tty_read_op(struct file *f, void *buf, size_t count)
{
    return tty_read(f->private, buf, count, may_block(f));
}

static ssize_t tty_write_op(struct file *f, const void *buf, size_t count)
{
    return tty_write(f->private, buf, count, may_block(f));
}

static long tty_ioctl_op(struct file *f, unsigned long request, void *arg)
{
    return tty_ioctl(f->private, request, arg);
}

static u32 tty_poll_op(struct file *f, struct poll_table *table)
{
    struct tty *tty = f->private;
    u32 ready = 0;
    u64 flags;

    poll_wait(table, &tty->changed);
    flags = spinlock_irqsave(&tty->lock);
    if (tty->hung_up) {
        ready = POLL_READABLE | POLL_WRITABLE | POLLHUP | POLLERR;
    } else {
        if (ldisc_readable(tty))
            ready |= POLL_READABLE;
        if (!tty->stopped && tty->ops->room(tty) >= LDISC_EXPANSION)
            ready |= POLL_WRITABLE;
    }
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return ready;
}

static int tty_stat_op(struct file *f, struct kstat *st)
{
    const struct tty *tty = f->private;

    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFCHR | 0620;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->rdev = tty->rdev;
    return 0;
}

static void count_file(struct tty *tty, bool opened)
{
    u64 flags = spinlock_irqsave(&tty->lock);

    if (opened)
        tty->files++;
    else if (--tty->files == 0 && tty->ops->last_close)
        tty->ops->last_close(tty);
    spinlock_unlock_irqrestore(&tty->lock, flags);
}

static int tty_release_op(struct file *f)
{
    count_file(f->private, false);
    tty_put(f->private);
    return 0;
}

static const struct file_ops tty_file_ops = {
    .read = tty_read_op,
    .write = tty_write_op,
    .ioctl = tty_ioctl_op,
    .poll = tty_poll_op,
    .stat = tty_stat_op,
    .release = tty_release_op,
};

int tty_open_file(struct tty *tty, u32 flags, struct file **out)
{
    struct file *f;

    if (tty_state(tty).hung_up)
        return -EIO;
    f = file_alloc(&tty_file_ops, tty, flags & ~O_NOCTTY);
    if (!f)
        return -ENOMEM;
    tty_get(tty);
    count_file(tty, true);
    if (!(flags & O_NOCTTY))
        tty_attach(tty);
    *out = f;
    return 0;
}
