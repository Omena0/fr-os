/*
 * limits.c - how much of everything a process may use. See limits.h.
 */
#include <cred.h>
#include <ktime.h>
#include <limits.h>
#include <list.h>
#include <process.h>
#include <signals.h>
#include <task.h>
#include <uapi/errno.h>
#include <uapi/signal.h>
#include <usage.h>
#include <vfs.h>

void limits_init(struct limits *l)
{
    static const struct { int resource; struct rlimit limit; } defaults[] = {
        { RLIMIT_STACK,   { 8ULL << 20, RLIM_INFINITY } },
        { RLIMIT_CORE,    { 0, RLIM_INFINITY } },
        { RLIMIT_NPROC,   { 256, 256 } },
        { RLIMIT_NOFILE,  { TASK_MAX_FDS, TASK_MAX_FDS } },
        { RLIMIT_MEMLOCK, { 8ULL << 20, 8ULL << 20 } },
        { RLIMIT_NICE,    { 0, 0 } },
        { RLIMIT_RTPRIO,  { 0, 0 } },
    };

    spinlock_init(&l->lock);
    l->next_warning = 0;
    for (size_t i = 0; i < RLIMIT_NLIMITS; i++)
        l->of[i] = (struct rlimit){ RLIM_INFINITY, RLIM_INFINITY };
    for (size_t i = 0; i < ARRAY_SIZE(defaults); i++)
        l->of[defaults[i].resource] = defaults[i].limit;
}

void limits_copy(struct limits *to, struct limits *from)
{
    u64 flags = spinlock_irqsave(&from->lock);

    for (size_t i = 0; i < RLIMIT_NLIMITS; i++)
        to->of[i] = from->of[i];
    spinlock_unlock_irqrestore(&from->lock, flags);
}

u64 limit_of(const struct task *t, int resource)
{
    return t ? __atomic_load_n(&t->process->limits.of[resource].rlim_cur, __ATOMIC_RELAXED)
             : RLIM_INFINITY;
}

int limits_change(struct task *t, int resource, const struct rlimit *new, struct rlimit *old)
{
    struct limits *l = &t->process->limits;
    struct rlimit *limit = &l->of[resource];
    bool may_raise = capable(CAP_SYS_RESOURCE);
    u64 flags;
    int rc = 0;

    if (new && new->rlim_cur > new->rlim_max)
        return -EINVAL;
    flags = spinlock_irqsave(&l->lock);
    if (old)
        *old = *limit;
    if (new && new->rlim_max > limit->rlim_max && !may_raise) {
        rc = -EPERM;
    } else if (new) {
        *limit = *new;
        if (resource == RLIMIT_CPU)
            l->next_warning = 0;
    }
    spinlock_unlock_irqrestore(&l->lock, flags);
    return rc;
}

/* ------------------------------------------------------- what a user has ----- */

/* A number that changes while this looks at it is the old or the new one. */
static u32 uid_of(const struct task *t)
{
    return __atomic_load_n(&t->process->cred.uid, __ATOMIC_RELAXED);
}

bool limits_allow_task(void)
{
    const struct task *me = current_task(), *t;
    u64 limit = limit_of(me, RLIMIT_NPROC), count = 0, flags;

    if (limit == RLIM_INFINITY || !uid_of(me) || capable(CAP_SYS_RESOURCE))
        return true;
    flags = spinlock_irqsave(&task_all_lock);
    list_for_each_entry(t, &task_all_list, all_node)
        count += uid_of(t) == uid_of(me);
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    return count < limit;
}

static u32 queued_in(const struct sig_queue *q)
{
    return __atomic_load_n(&q->rt_count, __ATOMIC_RELAXED);
}

bool limits_allow_signal_locked(const struct task *to)
{
    u64 limit = limit_of(to, RLIMIT_SIGPENDING), count = 0;
    const struct task *t;

    if (limit == RLIM_INFINITY)
        return true;
    list_for_each_entry(t, &task_all_list, all_node) {
        if (uid_of(t) != uid_of(to))
            continue;
        count += queued_in(&t->sig_queue);
        if (t->pid == t->tgid)
            count += queued_in(&t->process->queue);
    }
    return count < limit;
}

/* ----------------------------------------------------------- size of files ----- */

static u64 file_limit(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFREG ? limit_of(current_task(), RLIMIT_FSIZE)
                                              : RLIM_INFINITY;
}

int limits_check_write(const struct vfs_inode *in, u64 pos, size_t *count)
{
    u64 limit = file_limit(in);

    if (limit == RLIM_INFINITY || !*count)
        return 0;
    if (pos >= limit)
        return -EFBIG;
    *count = MIN(*count, limit - pos);
    return 0;
}

void limits_file_too_large(void)
{
    signal_send(current_task(), SIGXFSZ);
}

int limits_check_size(const struct vfs_inode *in, u64 size)
{
    if (size <= in->size || size <= file_limit(in))
        return 0;
    limits_file_too_large();
    return -EFBIG;
}

/* ---------------------------------------------------------------- CPU time ----- */

void limits_tick(struct task *t)
{
    struct siginfo_t info = { .si_signo = SIGXCPU, .si_code = SI_KERNEL };
    struct limits *l = &t->process->limits;
    struct usage used;
    u64 seconds, soft, hard, flags;

    if (limit_of(t, RLIMIT_CPU) == RLIM_INFINITY)
        return;
    used = usage_of_process(t->process);
    seconds = ktime_cycles_to_ns(used.user + used.system) / NSEC_PER_SEC;
    flags = spinlock_irqsave(&l->lock);
    soft = l->of[RLIMIT_CPU].rlim_cur;
    hard = l->of[RLIMIT_CPU].rlim_max;
    if (seconds >= hard)
        info.si_signo = SIGKILL;
    else if (seconds < MAX(soft, l->next_warning))
        info.si_signo = 0;
    l->next_warning = MAX(l->next_warning, info.si_signo ? seconds + 1 : 0);
    spinlock_unlock_irqrestore(&l->lock, flags);
    if (info.si_signo)
        signal_send_to_process(t->process, &info);
}
