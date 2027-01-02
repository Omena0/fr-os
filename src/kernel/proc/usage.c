/*
 * usage.c - the accounting of CPU time. See usage.h.
 */
#include <ktime.h>
#include <mm.h>
#include <process.h>
#include <signals.h>
#include <task.h>
#include <uapi/errno.h>
#include <uapi/resource.h>
#include <usage.h>

static void take_time(struct task *t, u64 *to)
{
    u64 now = ktime_cycles();

    *to += now - t->usage.since;
    t->usage.since = now;
}

void usage_enter_kernel(struct task *t)
{
    take_time(t, &t->usage.new_user);
}

void usage_leave_kernel(struct task *t)
{
    take_time(t, &t->usage.new_system);
}

static void raise_to(u64 *peak, u64 value)
{
    u64 old = __atomic_load_n(peak, __ATOMIC_RELAXED);

    while (old < value && !__atomic_compare_exchange_n(peak, &old, value, true,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

/* Threads of a process can do this at the same time. */
static void add(struct usage *to, const struct usage *from)
{
    __atomic_add_fetch(&to->user, from->user, __ATOMIC_RELAXED);
    __atomic_add_fetch(&to->system, from->system, __ATOMIC_RELAXED);
    __atomic_add_fetch(&to->faults, from->faults, __ATOMIC_RELAXED);
    __atomic_add_fetch(&to->voluntary, from->voluntary, __ATOMIC_RELAXED);
    __atomic_add_fetch(&to->involuntary, from->involuntary, __ATOMIC_RELAXED);
    raise_to(&to->memory_peak, __atomic_load_n(&from->memory_peak, __ATOMIC_RELAXED));
}

/* Hand over what is new. This runs in the kernel, so the time until now is of it. */
static void hand_over(struct task *t, struct usage new)
{
    take_time(t, &t->usage.new_system);
    new.user += t->usage.new_user;
    new.system += t->usage.new_system;
    t->usage.new_user = t->usage.new_system = 0;
    add(&t->usage.total, &new);
    if (t->process)
        add(&t->process->usage, &new);
}

void usage_switch(struct task *prev, struct task *next, bool waits)
{
    hand_over(prev, (struct usage){ .voluntary = waits, .involuntary = !waits });
    next->usage.since = prev->usage.since;
}

void usage_hand_over(struct task *t)
{
    hand_over(t, (struct usage){ 0 });
}

void usage_fault(struct task *t)
{
    hand_over(t, (struct usage){ .faults = 1 });
}

void usage_note_memory(struct task *t, const struct address_space *mm)
{
    if (mm && t->process)
        raise_to(&t->process->usage.memory_peak, mm->resident_peak);
}

static void hand_over_current(void)
{
    u64 flags = irq_save();

    hand_over(current_task(), (struct usage){ 0 });
    irq_restore(flags);
}

static struct usage copy_of(const struct usage *u)
{
    struct usage copy = { 0 };

    add(&copy, u);
    return copy;
}

struct usage usage_of_process(const struct sig_process *p)
{
    hand_over_current();
    return copy_of(&p->usage);
}

struct usage usage_of_thread(const struct task *t)
{
    hand_over_current();
    return copy_of(&t->usage.total);
}

struct usage usage_of_children(const struct sig_process *p)
{
    return copy_of(&p->usage_children);
}

void usage_add_child(struct sig_process *parent, const struct sig_process *child)
{
    add(&parent->usage_children, &child->usage);
    add(&parent->usage_children, &child->usage_children);
}

long usage_copy_to_user(u64 user_rusage, const struct usage *used)
{
    struct rusage usage = {
        .ru_utime = ns_to_timeval(ktime_cycles_to_ns(used->user)),
        .ru_stime = ns_to_timeval(ktime_cycles_to_ns(used->system)),
        .ru_maxrss = (s64)(used->memory_peak * (PAGE_SIZE / 1024)),
        .ru_minflt = (s64)used->faults,
        .ru_nvcsw = (s64)used->voluntary,
        .ru_nivcsw = (s64)used->involuntary,
    };

    return copy_to_user(user_rusage, &usage, sizeof(usage)) < 0 ? -EFAULT : 0;
}

long sys_getrusage(s64 who, u64 user_rusage)
{
    struct task *me = current_task();
    struct usage used;

    usage_note_memory(me, me->mm);     /* what it has had until now */
    switch (who) {
    case RUSAGE_SELF:
        used = usage_of_process(me->process);
        break;
    case RUSAGE_THREAD:
        used = usage_of_thread(me);
        used.memory_peak = usage_of_process(me->process).memory_peak;
        break;
    case RUSAGE_CHILDREN:
        used = usage_of_children(me->process);
        break;
    default:
        return -EINVAL;
    }
    return usage_copy_to_user(user_rusage, &used);
}
