/*
 * irq.c - who wants which interrupt. See irq.h.
 */
#include "irq_chip.h"
#include <cmdline.h>
#include <export.h>
#include <interrupt.h>
#include <klog.h>
#include <kstring.h>
#include <pmm.h>
#include <spinlock.h>
#include <textbuf.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("irq");

struct action {
    irq_fn fn;
    void *arg;
    const char *name;
    struct action *next;
};

/* By vector. A list is only changed with interrupts off, and read by their handler. */
static struct {
    struct action *actions;
    u64 count;
} vectors[IDT_ENTRIES];

static spinlock_t lock = SPINLOCK_INIT;
static const struct irq_chip *chip;

/* --------------------------------------------------------------- lists ----- */

static int attach(unsigned vector, irq_fn fn, void *arg, const char *name)
{
    struct action *new = kmalloc(sizeof(*new)), **at;
    u64 flags;

    if (!new)
        return -ENOMEM;
    *new = (struct action){ .fn = fn, .arg = arg, .name = name };
    flags = spinlock_irqsave(&lock);
    for (at = &vectors[vector].actions; *at; at = &(*at)->next)
        ;
    *at = new;
    spinlock_unlock_irqrestore(&lock, flags);
    return 0;
}

static void detach(unsigned vector, void *arg)
{
    u64 flags = spinlock_irqsave(&lock);
    struct action **at = &vectors[vector].actions, *old;

    while (*at && (*at)->arg != arg)
        at = &(*at)->next;
    old = *at;
    if (old)
        *at = old->next;
    spinlock_unlock_irqrestore(&lock, flags);
    kfree(old, sizeof(*old));
}

void irq_handle(unsigned vector)
{
    vectors[vector].count++;
    /* The APIC says that there was nothing. It does not want to hear that it is over. */
    if (vector == VECTOR_SPURIOUS)
        return;
    for (struct action *a = vectors[vector].actions; a; a = a->next)
        a->fn(a->arg);
    chip->end(vector);
}

/* --------------------------------------------------------------- lines ----- */

int irq_request(unsigned line, enum irq_trigger trigger, irq_fn fn, void *arg,
                const char *name)
{
    unsigned vector = VECTOR_LINE_BASE + line;
    bool first;
    int rc;

    if (line >= IRQ_LINES)
        return -EINVAL;
    first = !vectors[vector].actions;
    rc = attach(vector, fn, arg, name);
    if (rc == 0 && first)
        chip->enable(line, vector, trigger);
    return rc;
}
EXPORT_SYMBOL(irq_request);

void irq_free(unsigned line, void *arg)
{
    detach(VECTOR_LINE_BASE + line, arg);
    if (!vectors[VECTOR_LINE_BASE + line].actions)
        chip->disable(line);
}
EXPORT_SYMBOL(irq_free);

/* ------------------------------------------------------------- vectors ----- */

int irq_vector_request(irq_fn fn, void *arg, const char *name)
{
    if (chip == &pic_chip)
        return -ENODEV;
    for (unsigned v = VECTOR_MESSAGE_BASE; v < VECTOR_MESSAGE_END; v++)
        if (!vectors[v].actions) {
            int rc = attach(v, fn, arg, name);

            return rc < 0 ? rc : (int)v;
        }
    return -ENOSPC;
}

void irq_vector_free(unsigned vector, void *arg)
{
    detach(vector, arg);
}

void irq_vector_claim(unsigned vector, irq_fn fn, const char *name)
{
    attach(vector, fn, NULL, name);
}

/* --------------------------------------------------------------- start ----- */

static bool apic_is_wanted(void)
{
    const char *text = boot_cmdline();
    char key[32], value[8];
    bool has_value;

    while (cmdline_next(&text, key, sizeof(key), value, sizeof(value), &has_value))
        if (!strcmp(key, "noapic"))
            return false;
    return true;
}

void irq_init(void)
{
    pic_init();
    chip = apic_is_wanted() ? apic_init() : NULL;
    if (!chip)
        chip = &pic_chip;
    klog(KLOG_INFO, "interrupts come through the %s", chip->name);
}

/* ---------------------------------------------------- /proc/interrupts ----- */

static void show_vector(struct textbuf *out, unsigned vector)
{
    bool is_line = vector >= VECTOR_LINE_BASE && vector < VECTOR_LINE_BASE + IRQ_LINES;
    const struct action *a = vectors[vector].actions;

    text_printf(out, "%3u: %10llu   %-8s  ", is_line ? vector - VECTOR_LINE_BASE : vector,
                (unsigned long long)vectors[vector].count,
                is_line ? chip->name
                        : vector < VECTOR_MESSAGE_END ? "PCI-MSI" : "APIC");
    for (; a; a = a->next)
        text_printf(out, "%s%s", a->name, a->next ? ", " : "\n");
}

void irq_show(struct textbuf *out)
{
    u64 flags = spinlock_irqsave(&lock), unknown = 0;

    text_printf(out, "           CPU0\n");
    for (unsigned v = VECTOR_LINE_BASE; v < IDT_ENTRIES; v++) {
        if (vectors[v].actions)
            show_vector(out, v);
        else
            unknown += vectors[v].count;
    }
    text_printf(out, "ERR: %10llu\n", (unsigned long long)unknown);
    spinlock_unlock_irqrestore(&lock, flags);
}
