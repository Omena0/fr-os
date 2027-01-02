/*
 * wait.c - what parents learn about their children: wait4(2) and waitid(2).
 */
#include <kstring.h>
#include <pidfd.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>
#include <uapi/errno.h>
#include <uapi/resource.h>
#include <uapi/wait.h>
#include <usage.h>

#define WAIT_KINDS (__WNOTHREAD | __WALL | __WCLONE)

/* Which children a wait is for: a waitid(2) idtype and id. */
struct wait_selector {
    s64 idtype;
    s64 id;
};

/* What a wait found. `child` is NULL if nothing happened (WNOHANG). */
struct wait_event {
    struct task *child;     /* referenced; released by wait_event_done() */
    int code;               /* CLD_* */
    int status;             /* exit code or signal, by `code` */
    bool consumed;          /* the event will not be reported again */
};

/* Threads are on the list of children too, but are not children of their process. */
static bool wait_selects(const struct wait_selector *sel, u32 options,
                         const struct task *child)
{
    bool other = child->process->exit_signal != SIGCHLD;

    if (child->pid != child->tgid)
        return false;
    if (!(options & __WALL) && other != !!(options & __WCLONE))
        return false;
    switch (sel->idtype) {
    case P_PID:  return (s64)child->pid == sel->id;
    case P_PGID: return (s64)child->pgid == sel->id;
    default:     return true;
    }
}

/* Whether a child has ended. The main thread stands for the process, which goes
 * on until its last thread has exited. */
static bool wait_child_ended(const struct task *c)
{
    return c->state == TASK_ZOMBIE && c->process->live == 0;
}

/* The event `c` has to report, or 0. Called with task_all_lock held. */
static int wait_child_event(const struct task *c, u32 options, int *status)
{
    const struct sig_process *p = c->process;

    if (wait_child_ended(c)) {
        bool whole = p->group_exit;
        int sig = whole ? p->term_signal : c->term_signal;

        if (!(options & WEXITED))
            return 0;
        *status = sig ? sig : ((whole ? p->exit_code : c->exit_code) & 0xff);
        return sig ? CLD_KILLED : CLD_EXITED;
    }
    if (p->stop_unreported && (options & WSTOPPED)) {
        *status = p->stop_signal;
        return CLD_STOPPED;
    }
    if (p->continue_unreported && (options & WCONTINUED)) {
        *status = SIGCONT;
        return CLD_CONTINUED;
    }
    return 0;
}

static bool is_exit_event(const struct wait_event *ev)
{
    return ev->code == CLD_EXITED || ev->code == CLD_KILLED;
}

/*
 * Look for an event among the children of the process, whichever thread created
 * them, and unless WNOWAIT is given consume it: a zombie leaves the child list, a
 * stop or a continue is reported once. An exit beats a stop or a continue.
 * Returns -ECHILD when no selected child could ever report one. Called with
 * task_all_lock held.
 */
static long wait_scan(struct task *me, const struct wait_selector *sel,
                      u32 options, struct wait_event *ev)
{
    struct task *parent, *c;
    bool eligible = false;

    ev->child = NULL;
    list_for_each_entry(parent, &task_all_list, all_node) {
        if (parent->process != me->process || ((options & __WNOTHREAD) && parent != me))
            continue;
        list_for_each_entry(c, &parent->children, sibling) {
            int code, status;

            if (!wait_selects(sel, options, c))
                continue;
            if (!wait_child_ended(c) || (options & WEXITED))
                eligible = true;
            code = wait_child_event(c, options, &status);
            if (!code || (ev->child && !wait_child_ended(c)))
                continue;
            ev->child = c;
            ev->code = code;
            ev->status = status;
            if (is_exit_event(ev))
                goto found;
        }
    }
    if (!ev->child)
        return eligible ? 0 : -ECHILD;

found:
    task_get(ev->child);
    ev->consumed = !(options & WNOWAIT);
    if (!ev->consumed)
        return 0;
    if (is_exit_event(ev)) {
        list_del_init(&ev->child->sibling);
        ev->child->reaped = true;
    } else if (ev->code == CLD_STOPPED) {
        ev->child->process->stop_unreported = false;
    } else {
        ev->child->process->continue_unreported = false;
    }
    return 0;
}

/*
 * Finish with an event. If it was `delivered`, a consumed zombie is freed;
 * otherwise the event goes back, so a caller whose buffer turned bad does not
 * lose the child's status.
 */
static void wait_event_done(struct task *me, struct wait_event *ev,
                            bool delivered)
{
    bool exited = is_exit_event(ev);

    if (ev->consumed && !delivered) {
        u64 flags = spinlock_irqsave(&task_all_lock);

        if (exited) {
            ev->child->reaped = false;
            ev->child->parent = me;
            list_add_tail(&ev->child->sibling, &me->children);
        } else if (ev->code == CLD_STOPPED) {
            ev->child->process->stop_unreported = true;
        } else {
            ev->child->process->continue_unreported = true;
        }
        spinlock_unlock_irqrestore(&task_all_lock, flags);
    }
    if (ev->consumed && delivered && exited) {
        if (ev->child->process != me->process)
            usage_add_child(me->process, ev->child->process);
        task_put(ev->child);        /* the reference the child list held */
    }
    task_put(ev->child);
}

/* The body of wait4 and waitid: block until a selected child has an event. */
static long wait_for_event(struct task *me, const struct wait_selector *sel,
                           u32 options, struct wait_event *ev)
{
    for (;;) {
        u64 flags = spinlock_irqsave(&task_all_lock);
        long rc = wait_scan(me, sel, options, ev);

        if (rc < 0 || ev->child || (options & WNOHANG)) {
            spinlock_unlock_irqrestore(&task_all_lock, flags);
            return rc;
        }

        /*
         * Stay under task_all_lock until the task is off the run queue. A
         * child that becomes a zombie between the scan and the block would
         * wake a task that is still runnable (a no-op), and the parent would
         * then block with nothing left to wake it. task_exit_current() takes
         * the same lock before walking the children, so this closes the
         * window.
         *
         * A pending, unblocked signal with an action interrupts the wait,
         * exactly as it interrupts a nanosleep. Check after publishing the
         * block: signal_send() wakes a TASK_BLOCKED task, so a signal that
         * arrives in the window is either seen here or ends the sleep.
         */
        me->state = TASK_BLOCKED;
        sched_remove(me);
        if (signal_has_unblocked_action(me)) {
            me->state = TASK_RUNNING;
            spinlock_unlock_irqrestore(&task_all_lock, flags);
            if (signal_interrupted())
                return -ERESTARTSYS;
            continue;
        }
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        /* Look at the children first when woken: SIGCHLD comes with the event
         * that this call waits for, and must not interrupt it. */
        schedule();
    }
}

/* The status word wait4 stores, which the W* macros take apart. */
static int wait_status_word(const struct wait_event *ev)
{
    switch (ev->code) {
    case CLD_EXITED:  return ev->status << 8;
    case CLD_KILLED:  return ev->status;
    case CLD_STOPPED: return (ev->status << 8) | 0x7f;
    default:          return 0xffff;            /* continued */
    }
}

/* Fault a result buffer in before consuming an event for it. */
static bool wait_buffer_ok(struct task *me, u64 user, size_t size)
{
    return !user ||
           (me->mm && user_write_range_prepare(me->mm, user, size) == 0);
}

/*
 * wait4's pid: > 0 names one child, 0 any child in the caller's process group,
 * -1 any child, and < -1 any child in the group -pid.
 */
long sys_wait4(s64 pid, u64 wstatus, u64 options, u64 rusage)
{
    struct task *me = current_task();
    struct wait_selector sel = { P_ALL, 0 };
    struct wait_event ev;
    long rc;

    if (!me)
        return -ESRCH;
    if ((u32)options & ~(WNOHANG | WUNTRACED | WCONTINUED | WAIT_KINDS))
        return -EINVAL;
    if (!wait_buffer_ok(me, wstatus, sizeof(int)) ||
        !wait_buffer_ok(me, rusage, sizeof(struct rusage)))
        return -EFAULT;

    if (pid > 0)
        sel = (struct wait_selector){ P_PID, pid };
    else if (pid != -1)
        sel = (struct wait_selector){ P_PGID, pid ? -pid : (s64)me->pgid };

    rc = wait_for_event(me, &sel, (u32)options | WEXITED, &ev);
    if (rc < 0 || !ev.child)
        return rc;

    int status = wait_status_word(&ev);

    if (wstatus)
        rc = copy_to_user(wstatus, &status, sizeof(status));
    if (rc >= 0 && rusage) {
        struct usage used = usage_of_process(ev.child->process);

        rc = usage_copy_to_user(rusage, &used);
    }
    if (rc >= 0)
        rc = (long)ev.child->pid;
    wait_event_done(me, &ev, rc >= 0);
    return rc;
}

/* The child of a pidfd. One that is O_NONBLOCK says so for the wait too. */
static long select_pidfd(struct wait_selector *sel, bool *nonblock)
{
    struct file *f = fd_get(current_task(), (int)sel->id);
    const struct task *leader = f ? pidfd_task(f) : NULL;

    if (leader)
        *sel = (struct wait_selector){ P_PID, leader->pid };
    *nonblock = f && (f->f_flags & O_NONBLOCK);
    file_put(f);
    return leader ? 0 : f ? -EINVAL : -EBADF;
}

/* waitid(2). With WNOHANG and nothing to report, the information is all zero,
 * so si_pid tells the two outcomes apart. */
long sys_waitid(s64 idtype, s64 id, u64 infop, u64 options)
{
    const u32 events = WEXITED | WSTOPPED | WCONTINUED;
    struct task *me = current_task();
    struct wait_selector sel = { idtype, id };
    struct wait_event ev;
    struct siginfo_t info;
    bool nonblock = false;
    long rc;

    if (!me)
        return -ESRCH;
    if (((u32)options & ~(events | WNOHANG | WNOWAIT | WAIT_KINDS)) || !(options & events))
        return -EINVAL;
    if (idtype != P_ALL && idtype != P_PID && idtype != P_PGID && idtype != P_PIDFD)
        return -EINVAL;
    if (idtype != P_ALL && (id < 0 || (id == 0 && idtype == P_PID)))
        return -EINVAL;
    if (idtype == P_PGID && id == 0)
        sel.id = (s64)me->pgid;
    if (idtype == P_PIDFD) {
        rc = select_pidfd(&sel, &nonblock);
        if (rc < 0)
            return rc;
    }
    if (!wait_buffer_ok(me, infop, sizeof(info)))
        return -EFAULT;

    rc = wait_for_event(me, &sel, (u32)options | (nonblock ? WNOHANG : 0), &ev);
    if (rc < 0)
        return rc;
    if (!ev.child && nonblock && !(options & WNOHANG))
        return -EAGAIN;

    memset(&info, 0, sizeof(info));
    if (ev.child) {
        info.si_signo = SIGCHLD;
        info.si_code = ev.code;
        info.si_pid = (int)ev.child->pid;
        info.si_uid = (int)ev.child->process->cred.uid;
        info.si_status = ev.status;
    }
    if (infop)
        rc = copy_to_user(infop, &info, sizeof(info));
    if (ev.child)
        wait_event_done(me, &ev, rc >= 0);
    return rc < 0 ? rc : 0;
}
