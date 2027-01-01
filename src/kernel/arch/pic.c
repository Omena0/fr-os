/*
 * pic.c - the two 8259 interrupt controllers of the PC, for machines without an APIC and
 * for `noapic` on the command line.
 *
 * Each has 8 lines. Line 2 of the first one is where the second one is connected, so an
 * interrupt of the second one has to be ended at both.
 */
#include "irq_chip.h"
#include <interrupt.h>
#include <io.h>

#define PIC1_COMMAND 0x20
#define PIC1_MASK    0x21
#define PIC2_COMMAND 0xA0
#define PIC2_MASK    0xA1

#define ICW1_START_WITH_ICW4 0x11
#define ICW4_8086            0x01
#define OCW2_END             0x20
#define OCW3_READ_IN_SERVICE 0x0B

#define CASCADE_LINE 2

/* A PIC cannot give back an interrupt that went away in the meantime. It raises its last
 * line then, which is not in service. */
static bool is_spurious(unsigned line)
{
    u16 port = line < 8 ? PIC1_COMMAND : PIC2_COMMAND;

    if (line != 7 && line != 15)
        return false;
    outb(port, OCW3_READ_IN_SERVICE);
    return !(inb(port) & 0x80);
}

static void pic_end(unsigned vector)
{
    unsigned line = vector - VECTOR_LINE_BASE;

    if (line >= IRQ_LINES)
        return;
    if (is_spurious(line)) {
        if (line == 15)         /* the first one has seen a real one */
            outb(PIC1_COMMAND, OCW2_END);
        return;
    }
    if (line >= 8)
        outb(PIC2_COMMAND, OCW2_END);
    outb(PIC1_COMMAND, OCW2_END);
}

static void set_mask(unsigned line, bool masked)
{
    u16 port = line < 8 ? PIC1_MASK : PIC2_MASK;
    u8 bit = (u8)(1u << (line & 7)), mask = inb(port);

    outb(port, masked ? mask | bit : mask & (u8)~bit);
}

/* How a line triggers is up to the firmware. */
static void pic_enable(unsigned line, unsigned vector, enum irq_trigger trigger)
{
    u64 flags = irq_save();

    (void)vector;
    (void)trigger;
    set_mask(line, false);
    if (line >= 8)
        set_mask(CASCADE_LINE, false);
    irq_restore(flags);
}

static void pic_disable(unsigned line)
{
    u64 flags = irq_save();

    set_mask(line, true);
    irq_restore(flags);
}

const struct irq_chip pic_chip = {
    .name = "XT-PIC", .enable = pic_enable, .disable = pic_disable, .end = pic_end,
};

void pic_init(void)
{
    /* The firmware has the lines at vectors that are exceptions for the processor. This
     * also matters when the APIC takes over, as a last spurious one can still come. */
    outb(PIC1_COMMAND, ICW1_START_WITH_ICW4);
    outb(PIC2_COMMAND, ICW1_START_WITH_ICW4);
    outb(PIC1_MASK, VECTOR_LINE_BASE);
    outb(PIC2_MASK, VECTOR_LINE_BASE + 8);
    outb(PIC1_MASK, 1u << CASCADE_LINE);
    outb(PIC2_MASK, CASCADE_LINE);
    outb(PIC1_MASK, ICW4_8086);
    outb(PIC2_MASK, ICW4_8086);
    outb(PIC1_MASK, 0xFF);
    outb(PIC2_MASK, 0xFF);
}
