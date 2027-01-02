/*
 * tick.c - the interrupt of the clock. See tick.h.
 */
#include <console.h>
#include <cpu_features.h>
#include <interrupt.h>
#include <io.h>
#include <klog_buffer.h>
#include <ktime.h>
#include <panic.h>
#include <tick.h>

KLOG_SUBSYSTEM("tick");

static u64 period, next;        /* of the TSC, with the timer of the APIC */

static void tick(void *arg)
{
    (void)arg;
    console_blink_tick(ktime_mono_ns());
    klog_tick();
    /* The dispatcher calls sched_tick() when the interrupt is over. */
    idt_request_reschedule();
}

/* Each time is set from the last one and not from now, or the ticks would drift. */
static void tick_once(void *arg)
{
    u64 now = rdtsc();

    next += period;
    if (next <= now)
        next = now + period;    /* the machine was stopped for a while */
    apic_timer_set(next);
    tick(arg);
}

void tick_init(void)
{
    if (apic_timer_init(tick_once)) {
        period = cpu_features.tsc_khz * 1000 / TICK_HZ;
        next = rdtsc() + period;
        apic_timer_set(next);
    } else if (!pit_init(tick)) {
        panic("there is no timer");
    }
    klog(KLOG_INFO, "%u ticks in a second", TICK_HZ);
}
