/*
 * irq.h - interrupts of devices.
 *
 * A device of the old PC has one of 16 lines. A PCI device sends a message instead, which
 * pci_irq_request() in pci.h takes care of. Which controller is behind that, the I/O APIC
 * or the PIC of 1981, is the matter of arch/irq.c alone.
 *
 * docs/src/kernel/interrupt-handling.md describes all of it.
 */
#ifndef IRQ_H
#define IRQ_H

#include <types.h>

struct textbuf;

/* Lines of devices that every PC has. */
#define IRQ_LINE_TIMER      0
#define IRQ_LINE_KEYBOARD   1
#define IRQ_LINE_COM1       4
#define IRQ_LINE_MOUSE      12
#define IRQ_LINES           16

/* Runs with interrupts off, and must not sleep. With a line that several devices share, it
 * is also called for the interrupts of the others. */
typedef void (*irq_fn)(void *arg);

enum irq_trigger {
    IRQ_EDGE,                   /* devices of the old PC */
    IRQ_LEVEL,                  /* PCI devices, until they are told to stop */
};

/* Call `fn` for each interrupt on a line, and let it through. `name` is for
 * /proc/interrupts and has to stay valid. */
int irq_request(unsigned line, enum irq_trigger trigger, irq_fn fn, void *arg,
                const char *name);
/* When this returns, `fn` will not be called any more. `arg` is the one of the request. */
void irq_free(unsigned line, void *arg);

/* For messages: a vector of its own. Returns it, or -ENODEV if there is no APIC. */
int irq_vector_request(irq_fn fn, void *arg, const char *name);
void irq_vector_free(unsigned vector, void *arg);
/* What a device writes, and where to, in order to raise `vector`. */
void irq_message(unsigned vector, u64 *address, u32 *data);

/* Find a controller, with all lines off. After idt_init() and kmalloc_init(). */
void irq_init(void);
/* From the dispatcher. */
void irq_handle(unsigned vector);

void irq_show(struct textbuf *out);

#endif /* IRQ_H */
