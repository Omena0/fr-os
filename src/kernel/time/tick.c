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

/* Values of the TSC, with the timer of the APIC. Without that one, `period` is 0. */
static u64 period, next_tick;
static u64 next_event = ~0ULL;

static void tick(void *arg)
{
    (void)arg;
    console_blink_tick(ktime_mono_ns());
    klog_tick();
    /* The dispatcher does these when the interrupt is over. */
    idt_request(IDT_RUN_TIMERS | IDT_TICK);
}

static void program(void)
{
    apic_timer_set(MIN(next_tick, next_event));
}

static void time_has_come(void *arg)
{
    u64 now = rdtsc();

    if (now >= next_event) {
        next_event = ~0ULL;
        idt_request(IDT_RUN_TIMERS);
    }
    if (now >= next_tick) {
        /* Each tick is set from the last one and not from now, or they would drift. */
        next_tick += period;
        if (next_tick <= now)
            next_tick = now + period;       /* the machine was stopped for a while */
        tick(arg);
    }
    program();
}

void tick_set_event(u64 mono_ns)
{
    u64 flags;

    if (!period)
        return;
    flags = irq_save();
    next_event = ktime_mono_to_tsc(mono_ns);
    program();
    irq_restore(flags);
}

void tick_init(void)
{
    if (apic_timer_init(time_has_come)) {
        period = cpu_features.tsc_khz * 1000 / TICK_HZ;
        next_tick = rdtsc() + period;
        program();
    } else if (!pit_init(tick)) {
        panic("there is no timer");
    }
    klog(KLOG_INFO, "%u ticks in a second", TICK_HZ);
}
