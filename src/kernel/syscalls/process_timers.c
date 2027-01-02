/*
 * process_timers.c - setitimer(2) and timer_create(2): timers that send signals.
 *
 * A timer of timer_create(2) has at most one signal pending. What expires before that
 * is taken is counted, and is the overrun count of the signal.
 */
#include <types.h>
#include <ktime.h>
#include <process.h>
#include <process_timers.h>
#include <signals.h>
#include <spinlock.h>
#include <syscall.h>
#include <task.h>
#include <timer.h>
#include <uapi/errno.h>
#include <usage.h>
#include "syscalls.h"

/* Memory for a deleted timer may go only when its function cannot run any more, which
 * timer_stop() sees to. */
struct process_timer {
    struct timer timer;
    struct sig_process *process;
    int id;
    int clock;
    int signal;                 /* or 0 for SIGEV_NONE */
    u32 tid;                    /* of the thread that gets it, or 0 for any */
    union sigval value;
    bool pending;               /* a signal was sent and not taken yet */
    int overrun;                /* of the last signal that was taken */
};

static void alarm_expired(struct timer *timer)
{
    struct process_timers *timers =
        list_entry(timer, struct process_timers, alarm);
    struct siginfo_t info = { .si_signo = SIGALRM, .si_code = SI_KERNEL };

    signal_send_to_process(list_entry(timers, struct sig_process, timers), &info);
}

static void created_expired(struct timer *timer)
{
    struct process_timer *pt = list_entry(timer, struct process_timer, timer);
    struct siginfo_t info = {
        .si_signo = pt->signal,
        .si_code = SI_TIMER,
        .si_timerid = pt->id,
        .si_value = pt->value,
    };

    if (!pt->signal)
        return;
    /* The signal may be gone without having been taken, if the program set it to
     * SIG_IGN in the meantime. */
    if (__atomic_load_n(&pt->pending, __ATOMIC_ACQUIRE) &&
        signal_is_queued(pt->process, pt->tid, pt->signal))
        return;
    __atomic_store_n(&pt->pending, true, __ATOMIC_RELEASE);
    signal_send_to_thread(pt->process, pt->tid, &info);
}

/* ------------------------------------------------- life of the process ----- */

void process_timers_init(struct process_timers *timers)
{
    timer_init(&timers->alarm, alarm_expired);
    spinlock_init(&timers->cpu_lock);
    timers->virtual = timers->prof = (struct cpu_timer){ 0 };
    spinlock_init(&timers->lock);
    for (int id = 0; id < PROCESS_TIMERS_MAX; id++)
        timers->created[id] = NULL;
}

static long delete_timer(struct process_timers *timers, int id)
{
    struct process_timer *pt;

    spinlock_acquire(&timers->lock);
    pt = timers->created[id];
    timers->created[id] = NULL;
    if (pt)
        timer_stop(&pt->timer, NULL);
    spinlock_release(&timers->lock);
    if (!pt)
        return -EINVAL;
    kfree(pt, sizeof(*pt));
    return 0;
}

void process_timers_exec(struct process_timers *timers)
{
    for (int id = 0; id < PROCESS_TIMERS_MAX; id++)
        delete_timer(timers, id);
}

void process_timers_exit(struct process_timers *timers)
{
    timer_stop(&timers->alarm, NULL);
    process_timers_exec(timers);
}

void process_timers_delivered(struct process_timers *timers,
                              struct siginfo_t *info)
{
    struct process_timer *pt;

    /* The program can send this si_code itself, with any id. */
    if (info->si_timerid < 0 || info->si_timerid >= PROCESS_TIMERS_MAX)
        return;
    spinlock_acquire(&timers->lock);
    pt = timers->created[info->si_timerid];
    if (pt && pt->signal == info->si_signo) {
        u64 times = timer_take(&pt->timer);

        pt->overrun = times > 0 ? (int)MIN(times - 1, 0x7fffffffULL) : 0;
        info->si_overrun = pt->overrun;
        __atomic_store_n(&pt->pending, false, __ATOMIC_RELEASE);
    }
    spinlock_release(&timers->lock);
}

/* ------------------------------------------------------ setitimer(2) ------- */

static struct process_timers *own_timers(void)
{
    return &current_task()->process->timers;
}

/* The clock of a timer: the CPU time of the process, without the kernel for ITIMER_VIRTUAL. */
static u64 cpu_time(const struct sig_process *p, int which)
{
    struct usage used = usage_of_process(p);

    return ktime_cycles_to_ns(used.user + (which == ITIMER_PROF ? used.system : 0));
}

static struct cpu_timer *cpu_timer_of(struct process_timers *timers, int which)
{
    return which == ITIMER_PROF ? &timers->prof : &timers->virtual;
}

/* What the timer does now, and if `new` is not NULL, what it does from now on. */
static struct timer_setting cpu_timer_change(struct sig_process *p, int which,
                                             const struct timer_setting *new)
{
    struct cpu_timer *timer = cpu_timer_of(&p->timers, which);
    u64 now = cpu_time(p, which);
    u64 flags = spinlock_irqsave(&p->timers.cpu_lock);
    struct timer_setting old = { .interval = timer->interval };

    if (timer->next)
        old.left = timer->next > now ? timer->next - now : 1;
    if (new) {
        timer->next = !new->left ? 0 : new->left > ~0ULL - now ? ~0ULL : now + new->left;
        timer->interval = new->interval;
    }
    spinlock_unlock_irqrestore(&p->timers.cpu_lock, flags);
    return old;
}

static void cpu_timer_check(struct sig_process *p, int which, int signal)
{
    struct siginfo_t info = { .si_signo = signal, .si_code = SI_KERNEL };
    struct cpu_timer *timer = cpu_timer_of(&p->timers, which);
    bool expired;
    u64 now, flags;

    if (!__atomic_load_n(&timer->next, __ATOMIC_RELAXED))
        return;
    now = cpu_time(p, which);
    flags = spinlock_irqsave(&p->timers.cpu_lock);
    expired = timer->next && timer->next <= now;
    if (expired)
        timer->next = timer->interval
            ? timer->next + ((now - timer->next) / timer->interval + 1) * timer->interval : 0;
    spinlock_unlock_irqrestore(&p->timers.cpu_lock, flags);
    if (expired)
        signal_send_to_process(p, &info);
}

void process_timers_tick(struct task *t)
{
    if (!t->process)
        return;
    cpu_timer_check(t->process, ITIMER_VIRTUAL, SIGVTALRM);
    cpu_timer_check(t->process, ITIMER_PROF, SIGPROF);
}

static long put_itimerval(u64 to, struct timer_setting s)
{
    struct itimerval v = { ns_to_timeval(s.interval), ns_to_timeval(s.left) };

    /* A timer that runs never reads as 0, which means that it does not. */
    if (s.left && !v.it_value.tv_sec && !v.it_value.tv_usec)
        v.it_value.tv_usec = 1;
    return copy_to_user(to, &v, sizeof(v)) < 0 ? -EFAULT : 0;
}

long sc_setitimer(struct syscall_regs *r)
{
    struct timer *alarm = &own_timers()->alarm;
    struct timer_setting old, new;
    struct itimerval v = { 0 };
    int which = (int)arg0(r);

    if (which < ITIMER_REAL || which > ITIMER_PROF)
        return -EINVAL;
    if (arg1(r) && copy_from_user(&v, arg1(r), sizeof(v)) < 0)
        return -EFAULT;
    if (!timeval_to_ns(&v.it_value, &new.left) ||
        !timeval_to_ns(&v.it_interval, &new.interval))
        return -EINVAL;
    if (which != ITIMER_REAL)
        old = cpu_timer_change(current_task()->process, which, &new);
    else if (new.left)
        timer_start(alarm, ktime_deadline(new.left), new.interval, &old);
    else
        timer_stop(alarm, &old);
    return arg2(r) ? put_itimerval(arg2(r), old) : 0;
}

long sc_getitimer(struct syscall_regs *r)
{
    int which = (int)arg0(r);

    if (which < ITIMER_REAL || which > ITIMER_PROF)
        return -EINVAL;
    return put_itimerval(arg1(r), which == ITIMER_REAL
                                      ? timer_get(&own_timers()->alarm)
                                      : cpu_timer_change(current_task()->process, which, NULL));
}

/* --------------------------------------------------- timer_create(2) ------- */

static bool is_own_thread(int tid)
{
    struct task *t = tid > 0 ? task_find_by_tid((u32)tid) : NULL;
    bool own = t && t->process == current_task()->process;

    if (t)
        task_put(t);
    return own;
}

static bool event_is_valid(const struct sigevent *ev)
{
    if (ev->sigev_notify == SIGEV_NONE)
        return true;
    if (ev->sigev_signo <= 0 || ev->sigev_signo >= NSIG)
        return false;
    return ev->sigev_notify == SIGEV_SIGNAL ||
           (ev->sigev_notify == SIGEV_THREAD_ID && is_own_thread(ev->sigev_notify_thread_id));
}

/* timer_create(clock, sigevent, id). SIGEV_THREAD is for the libc. */
long sc_timer_create(struct syscall_regs *r)
{
    struct process_timers *timers = own_timers();
    struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGALRM };
    struct process_timer *pt;
    int clock = (int)(s32)arg0(r);
    int id;

    if (arg1(r) && copy_from_user(&ev, arg1(r), sizeof(ev)) < 0)
        return -EFAULT;
    if (!clock_is_valid(clock) || !event_is_valid(&ev))
        return -EINVAL;
    pt = kmalloc_zeroed(sizeof(*pt));
    if (!pt)
        return -ENOMEM;
    timer_init(&pt->timer, created_expired);
    pt->process = current_task()->process;
    pt->clock = clock;
    pt->signal = ev.sigev_notify == SIGEV_NONE ? 0 : ev.sigev_signo;
    pt->tid = ev.sigev_notify == SIGEV_THREAD_ID ? (u32)ev.sigev_notify_thread_id : 0;
    pt->value = ev.sigev_value;

    spinlock_acquire(&timers->lock);
    for (id = 0; id < PROCESS_TIMERS_MAX && timers->created[id]; id++)
        ;
    if (id < PROCESS_TIMERS_MAX) {
        pt->id = id;
        if (!arg1(r))
            pt->value.sival_int = id;
        timers->created[id] = pt;
    }
    spinlock_release(&timers->lock);

    if (id == PROCESS_TIMERS_MAX) {
        kfree(pt, sizeof(*pt));
        return -EAGAIN;
    }
    if (copy_to_user(arg2(r), &id, sizeof(id)) < 0) {
        delete_timer(timers, id);
        return -EFAULT;
    }
    return 0;
}

/* The timer with this id, with the lock held, or NULL without it. */
static struct process_timer *find_and_lock(struct process_timers *timers, u64 id)
{
    if (id >= PROCESS_TIMERS_MAX)
        return NULL;
    spinlock_acquire(&timers->lock);
    if (timers->created[id])
        return timers->created[id];
    spinlock_release(&timers->lock);
    return NULL;
}

long sc_timer_settime(struct syscall_regs *r)
{
    struct process_timers *timers = own_timers();
    struct process_timer *pt;
    struct timer_setting old;
    u64 value, interval;
    long rc;

    rc = itimerspec_from_user(arg2(r), &value, &interval);
    if (rc < 0)
        return rc;
    pt = find_and_lock(timers, arg0(r));
    if (!pt)
        return -EINVAL;
    timer_set_from_user(&pt->timer, pt->clock, (arg1(r) & TIMER_ABSTIME) != 0,
                        value, interval, &old);
    spinlock_release(&timers->lock);
    return arg3(r) ? itimerspec_to_user(arg3(r), old) : 0;
}

long sc_timer_gettime(struct syscall_regs *r)
{
    struct process_timers *timers = own_timers();
    struct process_timer *pt = find_and_lock(timers, arg0(r));
    struct timer_setting s;

    if (!pt)
        return -EINVAL;
    s = timer_get(&pt->timer);
    spinlock_release(&timers->lock);
    return itimerspec_to_user(arg1(r), s);
}

long sc_timer_getoverrun(struct syscall_regs *r)
{
    struct process_timers *timers = own_timers();
    struct process_timer *pt = find_and_lock(timers, arg0(r));
    long overrun;

    if (!pt)
        return -EINVAL;
    overrun = pt->overrun;
    spinlock_release(&timers->lock);
    return overrun;
}

long sc_timer_delete(struct syscall_regs *r)
{
    if (arg0(r) >= PROCESS_TIMERS_MAX)
        return -EINVAL;
    return delete_timer(own_timers(), (int)arg0(r));
}
