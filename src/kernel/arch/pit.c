/*
 * pit.c - the 8254 timer of the PC, for machines without a timer in the processor.
 */
#include <io.h>
#include <irq.h>
#include <tick.h>

#define PIT_CHANNEL0        0x40
#define PIT_COMMAND         0x43
#define PIT_RATE_GENERATOR  0x34        /* channel 0, both bytes, again and again */
#define PIT_HZ              1193182u

bool pit_init(irq_fn fn)
{
    unsigned divisor = PIT_HZ / TICK_HZ;

    outb(PIT_COMMAND, PIT_RATE_GENERATOR);
    outb(PIT_CHANNEL0, (u8)divisor);
    outb(PIT_CHANNEL0, (u8)(divisor >> 8));
    return irq_request(IRQ_LINE_TIMER, IRQ_EDGE, fn, NULL, "timer") == 0;
}
