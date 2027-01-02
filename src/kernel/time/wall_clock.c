/*
 * wall_clock.c - the time of day. See wall_clock.h.
 *
 * The time is a line through a point (`mono`, `wall`), with a speed near 1. A change of speed
 * moves the point to the present, so the time never jumps by it. While there is something to
 * make up for (adjtime), the line has a bend: until that is done the speed differs by
 * SLEW_SPEED.
 */
#include <wall_clock.h>
#include <ktime.h>
#include <spinlock.h>
#include <timer.h>
#include <waitqueue.h>
#include <uapi/errno.h>

/* Speeds are in billionths more than 1. */
#define BILLION     1000000000ll
#define SLEW_SPEED  500000ll
#define SLEW_TIME   (BILLION / SLEW_SPEED)          /* ns to make up for 1 ns */
#define SLEW_MAX    (30 * 86400 * BILLION)
#define WALL_MAX    (~0ull >> 1)                    /* the year 2262 */

#define FREQ_UNIT   65536
#define FREQ_MAX    (500 * FREQ_UNIT)
#define TICK_US     10000                           /* of struct timex */
#define TICK_MIN    9000
#define TICK_MAX    11000

static spinlock_t lock = SPINLOCK_INIT;             /* guards all of these */
static u64 mono, wall;
static s64 speed;                                   /* from `freq` and `tick` */
static s64 slew;                                    /* ns to make up for, from the point on */
static u32 jumps;
/* What programs have set, for others to read. */
static struct timex settings = { .status = STA_UNSYNC, .tick = TICK_US,
                                 .maxerror = 16000000, .esterror = 16000000 };

struct wait_queue wall_clock_changes = WAIT_QUEUE_INIT(wall_clock_changes);

/* How far the clock goes in `ns` at a speed. */
static u64 distance(u64 ns, s64 at)
{
    return ns + (u64)((s64)(ns / BILLION) * at + (s64)(ns % BILLION) * at / BILLION);
}

/* How long it takes to go that far, rounded up. */
static u64 duration(u64 ns, s64 at)
{
    u64 total = (u64)(BILLION + at);

    return ns / total * BILLION + (ns % total * BILLION + total - 1) / total;
}

static u64 bend(void)
{
    return (u64)(slew < 0 ? -slew : slew) * SLEW_TIME;
}

static s64 speed_before_bend(void)
{
    return speed + (slew < 0 ? -SLEW_SPEED : SLEW_SPEED);
}

static u64 wall_at_locked(u64 when)
{
    u64 passed = when > mono ? when - mono : 0, first = MIN(passed, bend());

    return wall + distance(first, speed_before_bend()) + distance(passed - first, speed);
}

/* Move the point to the present. */
static void catch_up_locked(void)
{
    u64 now = ktime_mono_ns(), left = bend(), passed = now > mono ? now - mono : 0;

    wall = wall_at_locked(now);
    left = left > passed ? (left - passed) / SLEW_TIME : 0;
    slew = slew < 0 ? -(s64)left : (s64)left;
    mono = now;
}

void wall_clock_init(u64 ns)
{
    wall = ns;
}

u32 wall_clock_jumps(void)
{
    return __atomic_load_n(&jumps, __ATOMIC_ACQUIRE);
}

u64 ktime_realtime_ns(void)
{
    u64 flags = spinlock_irqsave(&lock);
    u64 now = wall_at_locked(ktime_mono_ns());

    spinlock_unlock_irqrestore(&lock, flags);
    return now;
}

u64 wall_clock_to_mono(u64 ns)
{
    u64 flags = spinlock_irqsave(&lock);
    u64 first = bend(), ahead = ns > wall ? ns - wall : 0, when;
    u64 before = distance(first, speed_before_bend());

    /* After 2262 is never, and the sum below cannot overflow. */
    if (ns > WALL_MAX)
        when = ~0ull;
    else if (ahead <= before)
        when = mono + duration(ahead, speed_before_bend());
    else
        when = mono + first + duration(ahead - before, speed);
    spinlock_unlock_irqrestore(&lock, flags);
    return when;
}

/* Everybody who waits for a time of this clock has to look again. */
static void changed(void)
{
    timers_wall_clock_changed();
    wait_queue_wake(&wall_clock_changes);
}

static long jump_locked(u64 to)
{
    if (to < mono || to > WALL_MAX)
        return -EINVAL;
    wall = to;
    __atomic_add_fetch(&jumps, 1, __ATOMIC_RELEASE);
    return 0;
}

long wall_clock_set(u64 ns)
{
    u64 flags = spinlock_irqsave(&lock);
    long rc;

    catch_up_locked();
    rc = jump_locked(ns);
    if (!rc) {
        slew = 0;
        settings.status |= STA_UNSYNC;
    }
    spinlock_unlock_irqrestore(&lock, flags);
    if (!rc)
        changed();
    return rc;
}

/* ------------------------------------------------------- clock_adjtime(2) ------- */

/* The time to add for ADJ_SETOFFSET. */
static bool step_from(const struct timex *tx, s64 *ns)
{
    s64 unit = tx->modes & ADJ_NANO ? 1 : 1000;

    if (tx->time.tv_usec < 0 || tx->time.tv_usec >= BILLION / unit ||
        tx->time.tv_sec > (s64)(WALL_MAX / BILLION) || tx->time.tv_sec < -(s64)(WALL_MAX / BILLION))
        return false;
    *ns = tx->time.tv_sec * BILLION;
    return !__builtin_add_overflow(*ns, tx->time.tv_usec * unit, ns);
}

static bool is_valid(const struct timex *tx)
{
    const u32 known = ADJ_FREQUENCY | ADJ_MAXERROR | ADJ_ESTERROR | ADJ_STATUS | ADJ_TAI |
                      ADJ_SETOFFSET | ADJ_MICRO | ADJ_NANO | ADJ_TICK;
    s64 step;

    if (tx->modes == ADJ_OFFSET_SS_READ)
        return true;
    if (tx->modes == ADJ_OFFSET_SINGLESHOT)
        return tx->offset <= SLEW_MAX / 1000 && tx->offset >= -SLEW_MAX / 1000;
    return !(tx->modes & ~known) &&
           !(tx->modes & ADJ_STATUS && tx->status & ~(STA_UNSYNC | STA_NANO)) &&
           !(tx->modes & ADJ_TICK && (tx->tick < TICK_MIN || tx->tick > TICK_MAX)) &&
           !(tx->modes & ADJ_SETOFFSET && !step_from(tx, &step));
}

static long change_locked(const struct timex *tx)
{
    u32 modes = tx->modes;
    s64 step = 0;
    long rc;

    if (modes & ADJ_SETOFFSET) {
        step_from(tx, &step);
        if (step < 0 && (u64)-step > wall)
            return -EINVAL;
        rc = jump_locked(wall + (u64)step);
        if (rc < 0)
            return rc;
    }
    if (modes & ADJ_FREQUENCY)
        settings.freq = MAX(MIN(tx->freq, (long)FREQ_MAX), -(long)FREQ_MAX);
    if (modes & ADJ_TICK)
        settings.tick = tx->tick;
    if (modes & ADJ_MAXERROR)
        settings.maxerror = tx->maxerror;
    if (modes & ADJ_ESTERROR)
        settings.esterror = tx->esterror;
    if (modes & ADJ_TAI)
        settings.tai = (int)tx->constant;
    if (modes & ADJ_STATUS)
        settings.status = (settings.status & STA_NANO) | (tx->status & STA_UNSYNC);
    if (modes & ADJ_NANO)
        settings.status |= STA_NANO;
    else if (modes & ADJ_MICRO)
        settings.status &= ~STA_NANO;
    speed = settings.freq * 1000 / FREQ_UNIT + (settings.tick - TICK_US) * (BILLION / TICK_US);
    return 0;
}

static void describe_locked(struct timex *tx, s64 left)
{
    bool nano = settings.status & STA_NANO, single = tx->modes & 0x8000;
    u32 modes = tx->modes;

    *tx = settings;
    tx->modes = modes;
    tx->offset = single ? left / 1000 : 0;
    tx->constant = 2;
    tx->precision = 1;
    tx->tolerance = FREQ_MAX;
    tx->time.tv_sec = (s64)(wall / BILLION);
    tx->time.tv_usec = (s64)(wall % BILLION) / (nano ? 1 : 1000);
}

long wall_clock_adjust(struct timex *tx)
{
    bool changes = tx->modes && tx->modes != ADJ_OFFSET_SS_READ;
    long rc = 0;
    s64 left;
    u64 flags;

    if (!is_valid(tx))
        return -EINVAL;
    flags = spinlock_irqsave(&lock);
    catch_up_locked();
    left = slew;
    if (tx->modes == ADJ_OFFSET_SINGLESHOT)
        slew = tx->offset * 1000;
    else if (changes)
        rc = change_locked(tx);
    if (!rc) {
        describe_locked(tx, left);
        rc = settings.status & STA_UNSYNC ? TIME_ERROR : TIME_OK;
    }
    spinlock_unlock_irqrestore(&lock, flags);
    if (changes && rc >= 0)
        changed();
    return rc;
}
