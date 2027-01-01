/*
 * tick.h - the interrupt that comes TICK_HZ times a second, which the scheduler and the
 * timers live on.
 */
#ifndef TICK_H
#define TICK_H

#include <irq.h>
#include <types.h>

#define TICK_HZ 100u

/* Start it, after irq_init(). */
void tick_init(void);

/* arch/apic.c: call `fn` when the time has come that was set last. Returns false if there
 * is no such timer. The time is a value of the TSC, and can have passed already. */
bool apic_timer_init(irq_fn fn);
void apic_timer_set(u64 tsc);

/* arch/pit.c: call `fn` at each tick. */
bool pit_init(irq_fn fn);

#endif /* TICK_H */
