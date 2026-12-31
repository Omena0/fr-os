/*
 * timer.c - doing something at a later time. See timer.h.
 */
#include <timer.h>
#include <ktime.h>
#include <sched.h>
#include <spinlock.h>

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

    /* A timer that is due but has not seen its tick yet still runs. */
    if (timer->running)
        s.left = timer->next > now ? timer->next - now : 1;
    return s;
}

static void change(struct timer *timer, bool run, u64 next, u64 interval,
                   struct timer_setting *old)
{
    u64 flags = spinlock_irqsave(&timer_lock);

    if (old)
        *old = setting_locked(timer);
    remove_locked(timer);
    timer->next = next;
    timer->interval = interval;
    timer->expirations = 0;
    if (run)
        insert_locked(timer);
    spinlock_unlock_irqrestore(&timer_lock, flags);
}

void timer_start(struct timer *timer, u64 next, u64 interval,
                 struct timer_setting *old)
{
    change(timer, true, next, interval, old);
}

void timer_stop(struct timer *timer, struct timer_setting *old)
{
    change(timer, false, 0, 0, old);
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

void timer_tick(void)
{
    u64 now = ktime_mono_ns();
    u64 flags = spinlock_irqsave(&timer_lock);
    bool any = false;

    while (!list_empty(&running)) {
        struct timer *timer = list_entry(running.next, struct timer, node);

        if (timer->next > now)
            break;
        remove_locked(timer);
        if (timer->interval) {
            u64 times = (now - timer->next) / timer->interval + 1;

            timer->expirations += times;
            timer->next += times * timer->interval;
            insert_locked(timer);
        } else {
            timer->expirations++;
        }
        timer->expired(timer);
        any = true;
    }
    spinlock_unlock_irqrestore(&timer_lock, flags);

    /* What the timers woke could not take the CPU under the lock. */
    if (any)
        sched_preempt_if_outranked();
}
