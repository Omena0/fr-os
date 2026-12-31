/*
 * session.c - sessions and job control.
 *
 * A terminal knows the session it controls, and nothing else does: a process finds
 * its controlling terminal through its session id. So there is one relation to
 * keep right, and it ends for every process at the same time.
 */
#include <process.h>
#include <signals.h>
#include <tty.h>
#include <uapi/errno.h>
#include "internal.h"

/* SIGCONT follows, because a stopped program could not act on the SIGHUP. */
static void hang_up_group(u32 pgid)
{
    if (!pgid)
        return;
    signal_group(pgid, SIGHUP);
    signal_group(pgid, SIGCONT);
}

void tty_leave_session(struct tty *tty, u32 session)
{
    u64 flags = spinlock_irqsave(&tty->lock);
    u32 group = 0;

    if (session && tty->session == session) {
        group = tty->foreground;
        tty->foreground = 0;
        __atomic_store_n(&tty->session, 0, __ATOMIC_RELEASE);
    }
    spinlock_unlock_irqrestore(&tty->lock, flags);

    hang_up_group(group);
    /* A shell hears of it too, when it is not in the foreground itself. */
    if (tty->hung_up && session != group)
        hang_up_group(session);
}

void tty_end_session(u32 sid)
{
    struct tty *tty = tty_of_session(sid);

    if (!tty)
        return;
    tty_leave_session(tty, sid);
    tty_put(tty);
}

int tty_attach(struct tty *tty)
{
    const struct task *me = current_task();
    struct tty *had = tty_of_session(me->sid);
    int rc = -EPERM;
    u64 flags;

    if (had) {
        tty_put(had);
        return had == tty ? 0 : -EPERM;
    }
    if (me->tgid != me->sid)
        return -EPERM;

    flags = spinlock_irqsave(&tty->lock);
    if (!tty->session && !tty->hung_up) {
        tty->foreground = me->pgid;
        __atomic_store_n(&tty->session, me->sid, __ATOMIC_RELEASE);
        rc = 0;
    }
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return rc;
}

int tty_detach(struct tty *tty)
{
    const struct task *me = current_task();

    if (!me->sid || tty_state(tty).session != me->sid)
        return -ENOTTY;
    /* Only the leader can, and it does so for the whole session. Another process
     * gets rid of the terminal with setsid(2). */
    if (me->tgid != me->sid)
        return -EPERM;
    tty_leave_session(tty, me->sid);
    return 0;
}

/*
 * A program that blocks or ignores the signal gets an error for a read and may go
 * on otherwise. That is how a shell takes the terminal back. In an orphaned group
 * there is nobody left who could continue a stopped program, so there the call
 * fails.
 */
int tty_check_foreground(struct tty *tty, int sig)
{
    const struct task *me = current_task();
    struct tty_state state = tty_state(tty);

    if (state.session != me->sid || !state.foreground ||
        state.foreground == me->pgid)
        return 0;
    if (signal_is_discarded(me, sig))
        return sig == SIGTTIN ? -EIO : 0;
    if (signal_group_is_orphaned(me->pgid))
        return -EIO;
    signal_group(me->pgid, sig);
    /* Start the call over once the program goes on: the terminal may have other
     * settings by then. */
    return -ERESTARTSYS;
}

int tty_set_foreground(struct tty *tty, int pgrp)
{
    const struct task *me = current_task();
    u32 sid;
    u64 flags;
    int rc;

    if (pgrp <= 0)
        return -EINVAL;
    if (tty_state(tty).session != me->sid)
        return -ENOTTY;
    rc = tty_check_foreground(tty, SIGTTOU);
    if (rc < 0)
        return rc;
    sid = signal_group_session((u32)pgrp);
    if (sid != me->sid)
        return sid ? -EPERM : -ESRCH;

    flags = spinlock_irqsave(&tty->lock);
    if (tty->session == me->sid)
        tty->foreground = (u32)pgrp;
    else
        rc = -ENOTTY;
    spinlock_unlock_irqrestore(&tty->lock, flags);
    return rc;
}
