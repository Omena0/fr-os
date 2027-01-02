/*
 * timer.c - doing something at a later time. See timer.h.
 */
#include <timer.h>
#include <ktime.h>
#include <sched.h>
#include <spinlock.h>
#include <tick.h>
#include <wall_clock.h>

/* A timer with an interval does not interrupt more often than this. It counts what it
 * missed. */
#define INTERVAL_MIN 50000ull

/* Guards the list and every field of every timer. */
static spinlock_t timer_lock = SPINLOCK_INIT;
static struct list_head running = LIST_HEAD_INIT(running);

void timer_init(struct timer *timer, timer_fn expired)
{
    *timer = (struct timer){ .expired = expired };
    list_init(&timer->node);
}

static void insert_locked(struct timer *timer)
{
    struct list_head *pos = running.next;

    while (pos != &running &&
           list_entry(pos, struct timer, node)->next <= timer->next)
        pos = pos->next;
    __list_add(&timer->node, pos->prev, pos);
    timer->running = true;
}

/* The interrupt for the first one. */
static void program_locked(u64 not_before)
{
    if (!list_empty(&running))
        tick_set_event(MAX(list_entry(running.next, struct timer, node)->next, not_before));
}

static void remove_locked(struct timer *timer)
{
    if (timer->running)
        list_del_init(&timer->node);
    timer->running = false;
}

static struct timer_setting setting_locked(const struct timer *timer)
{
    struct timer_setting s = { .interval = timer->interval };
    u64 now = ktime_mono_ns();

    /* A timer that is due but has not seen its interrupt yet still runs. */
    if (timer->running)
        s.left = timer->next > now ? timer->next - now : 1;
    return s;
}

/* With `wall`, that says when, and not `next`. */
static void change(struct timer *timer, bool run, u64 next, u64 wall, u64 interval,
                   struct timer_setting *old)
{
    u64 flags = spinlock_irqsave(&timer_lock);

    if (old)
        *old = setting_locked(timer);
    remove_locked(timer);
    timer->wall = wall;
    timer->next = wall ? wall_clock_to_mono(wall) : next;
    timer->interval = interval;
    timer->expirations = 0;
    if (run) {
        insert_locked(timer);
        if (running.next == &timer->node)
            program_locked(0);
    }
    spinlock_unlock_irqrestore(&timer_lock, flags);
}

void timer_start(struct timer *timer, u64 next, u64 interval,
                 struct timer_setting *old)
{
    change(timer, true, next, 0, interval, old);
}

void timer_start_wall(struct timer *timer, u64 wall, u64 interval,
                      struct timer_setting *old)
{
    change(timer, true, 0, wall, interval, old);
}

void timers_wall_clock_changed(void)
{
    u64 flags = spinlock_irqsave(&timer_lock);
    struct list_head old = LIST_HEAD_INIT(old);

    list_splice_init(&running, &old);
    while (!list_empty(&old)) {
        struct timer *timer = list_entry(old.next, struct timer, node);

        list_del_init(&timer->node);
        if (timer->wall)
            timer->next = wall_clock_to_mono(timer->wall);
        insert_locked(timer);
    }
    program_locked(0);
    spinlock_unlock_irqrestore(&timer_lock, flags);
}

void timer_stop(struct timer *timer, struct timer_setting *old)
{
    change(timer, false, 0, 0, 0, old);     /* an interrupt that is too early does no harm */
}

struct timer_setting timer_get(struct timer *timer)
{
    u64 flags = spinlock_irqsave(&timer_lock);
    struct timer_setting s = setting_locked(timer);

    spinlock_unlock_irqrestore(&timer_lock, flags);
    return s;
}

u64 timer_take(struct timer *timer)
{
    u64 flags = spinlock_irqsave(&timer_lock);
    u64 n = timer->expirations;

    timer->expirations = 0;
    spinlock_unlock_irqrestore(&timer_lock, flags);
    return n;
}

/* To the next expiry of a timer with an interval. Returns how many have passed. */
static u64 advance_locked(struct timer *timer, u64 now)
{
    u64 *due = timer->wall ? &timer->wall : &timer->next, times = 1;

    if (timer->wall)
        now = ktime_realtime_ns();
    if (now > *due)
        times = (now - *due) / timer->interval + 1;
    *due += times * timer->interval;
    if (timer->wall)
        timer->next = wall_clock_to_mono(timer->wall);
    return times;
}

void timer_run(void)
{
    u64 now = ktime_mono_ns(), not_before = 0;
    u64 flags = spinlock_irqsave(&timer_lock);
    bool any = false;

    while (!list_empty(&running)) {
        struct timer *timer = list_entry(running.next, struct timer, node);

        if (timer->next > now)
            break;
        remove_locked(timer);
        if (timer->interval) {
            timer->expirations += advance_locked(timer, now);
            insert_locked(timer);
            not_before = now + INTERVAL_MIN;
        } else {
            timer->expirations++;
        }
        timer->expired(timer);
        any = true;
    }
    program_locked(not_before);
    spinlock_unlock_irqrestore(&timer_lock, flags);

    /* What the timers woke could not take the CPU under the lock. */
    if (any)
        sched_preempt_if_outranked();
}
