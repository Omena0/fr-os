/*
 * irq_chip.h - what arch/irq.c wants from an interrupt controller, and the timers that come
 * with them.
 */
#ifndef ARCH_IRQ_CHIP_H
#define ARCH_IRQ_CHIP_H

#include <irq.h>

struct irq_chip {
    const char *name;
    /* Let a line through, as `vector`. */
    void (*enable)(unsigned line, unsigned vector, enum irq_trigger trigger);
    void (*disable)(unsigned line);
    /* The handlers of `vector` are done. */
    void (*end)(unsigned vector);
};

/* Interrupts for which arch/irq.c does not choose the vector. */
void irq_vector_claim(unsigned vector, irq_fn fn, const char *name);

/* pic.c. It always gets its own vectors, and starts with all lines off. */
void pic_init(void);
extern const struct irq_chip pic_chip;

/* apic.c. Returns NULL if there is none. */
const struct irq_chip *apic_init(void);

#endif /* ARCH_IRQ_CHIP_H */
