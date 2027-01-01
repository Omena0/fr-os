/*
 * irq.c - interrupts of PCI devices.
 *
 * A device writes a number to an address instead of pulling a line: that is a message
 * (MSI), and all devices of today can do it. MSI-X has a table of them in the memory of the
 * device. Without an APIC only the lines are left, which several devices may share.
 */
#include <export.h>
#include <irq.h>
#include <klog.h>
#include <pci.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("pci");

#define MSI_CONTROL         0x02
#define   MSI_ENABLE          0x0001
#define   MSI_MULTIPLE        0x0070    /* how many messages it may use */
#define   MSI_64_BIT          0x0080
#define MSI_ADDRESS         0x04
#define MSI_ADDRESS_HIGH    0x08        /* if it has 64 bits, and all else is after that */
#define MSI_DATA            0x08

#define MSIX_CONTROL        0x02
#define   MSIX_ENABLE         0x8000
#define   MSIX_MASK_ALL       0x4000
#define MSIX_TABLE          0x04        /* its BAR in the lowest 3 bits, and its offset */

struct msix_entry {
    u32 address, address_high, data;
    u32 control;                        /* bit 0: masked */
};

static void use_line(struct pci_device *dev, bool on)
{
    u16 command = pci_read16(dev, PCI_COMMAND);

    pci_write16(dev, PCI_COMMAND,
                on ? command & (u16)~PCI_COMMAND_NO_INTX : command | PCI_COMMAND_NO_INTX);
}

static int set_msix(struct pci_device *dev, unsigned at, unsigned vector)
{
    u32 table = pci_read32(dev, at + MSIX_TABLE), data;
    volatile struct msix_entry *entry;
    u64 address;

    /* Only the first one. The others are masked after a reset. */
    entry = pci_map_bar(dev, table & 7, table & ~7u, sizeof(*entry));
    if (!entry)
        return -ENOMEM;
    irq_message(vector, &address, &data);
    pci_write16(dev, at + MSIX_CONTROL, MSIX_ENABLE | MSIX_MASK_ALL);
    entry->address = (u32)address;
    entry->address_high = (u32)(address >> 32);
    entry->data = data;
    entry->control = 0;
    pci_write16(dev, at + MSIX_CONTROL, MSIX_ENABLE);
    mmio_unmap(entry, sizeof(*entry));
    return 0;
}

static void set_msi(struct pci_device *dev, unsigned at, unsigned vector)
{
    u16 control = pci_read16(dev, at + MSI_CONTROL);
    unsigned more = control & MSI_64_BIT ? 4 : 0;
    u64 address;
    u32 data;

    irq_message(vector, &address, &data);
    pci_write32(dev, at + MSI_ADDRESS, (u32)address);
    if (more)
        pci_write32(dev, at + MSI_ADDRESS_HIGH, (u32)(address >> 32));
    pci_write16(dev, at + MSI_DATA + more, (u16)data);
    pci_write16(dev, at + MSI_CONTROL, (control & (u16)~MSI_MULTIPLE) | MSI_ENABLE);
}

static int request_message(struct pci_device *dev, irq_fn fn, void *arg, const char *name)
{
    unsigned msix = pci_find_capability(dev, PCI_CAP_MSIX, 0);
    unsigned msi = pci_find_capability(dev, PCI_CAP_MSI, 0);
    int vector;

    if (!msix && !msi)
        return -ENODEV;
    vector = irq_vector_request(fn, arg, name);
    if (vector < 0)
        return vector;
    use_line(dev, false);
    if (msix && set_msix(dev, msix, (unsigned)vector) == 0) {
        dev->irq_kind = PCI_IRQ_MSIX;
    } else if (msi) {
        set_msi(dev, msi, (unsigned)vector);
        dev->irq_kind = PCI_IRQ_MSI;
    } else {
        use_line(dev, true);
        irq_vector_free((unsigned)vector, arg);
        return -ENODEV;
    }
    dev->irq_vector = (u8)vector;
    return 0;
}

int pci_irq_request(struct pci_device *dev, irq_fn fn, void *arg, const char *name)
{
    int rc = request_message(dev, fn, arg, name);

    if (rc == 0 || rc == -ENOMEM)
        return rc;
    if (!dev->irq_line || dev->irq_line >= IRQ_LINES)
        return -ENODEV;
    rc = irq_request(dev->irq_line, IRQ_LEVEL, fn, arg, name);
    if (rc == 0) {
        dev->irq_kind = PCI_IRQ_LINE;
        use_line(dev, true);
    }
    return rc;
}
EXPORT_SYMBOL(pci_irq_request);

void pci_irq_free(struct pci_device *dev, void *arg)
{
    unsigned at;

    switch (dev->irq_kind) {
    case PCI_IRQ_MSIX:
        at = pci_find_capability(dev, PCI_CAP_MSIX, 0);
        pci_write16(dev, at + MSIX_CONTROL, MSIX_MASK_ALL);
        irq_vector_free(dev->irq_vector, arg);
        break;
    case PCI_IRQ_MSI:
        at = pci_find_capability(dev, PCI_CAP_MSI, 0);
        pci_write16(dev, at + MSI_CONTROL,
                    pci_read16(dev, at + MSI_CONTROL) & (u16)~MSI_ENABLE);
        irq_vector_free(dev->irq_vector, arg);
        break;
    case PCI_IRQ_LINE:
        use_line(dev, false);
        irq_free(dev->irq_line, arg);
        break;
    case PCI_IRQ_NONE:
        break;
    }
    dev->irq_kind = PCI_IRQ_NONE;
}
EXPORT_SYMBOL(pci_irq_free);
