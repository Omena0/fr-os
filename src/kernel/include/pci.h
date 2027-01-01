/*
 * pci.h - the PCI bus: devices, their configuration space, and drivers for them.
 *
 * PCI Express devices appear here as well, with the first 256 bytes of their
 * configuration space. docs/src/drivers/pci.md describes how to write a driver.
 */
#ifndef PCI_H
#define PCI_H

#include <irq.h>
#include <list.h>
#include <types.h>

/* Registers of the configuration space. */
#define PCI_VENDOR_ID          0x00
#define PCI_DEVICE_ID          0x02
#define PCI_COMMAND            0x04
#define PCI_STATUS             0x06
#define PCI_REVISION           0x08   /* and the class in the three bytes above */
#define PCI_HEADER_TYPE        0x0E
#define PCI_BAR0               0x10
#define PCI_SECONDARY_BUS      0x19   /* of a bridge */
#define PCI_SUBSYSTEM_VENDOR   0x2C
#define PCI_SUBSYSTEM_ID       0x2E
#define PCI_CAPABILITIES       0x34
#define PCI_INTERRUPT_LINE     0x3C

#define PCI_COMMAND_IO         0x0001
#define PCI_COMMAND_MEMORY     0x0002
#define PCI_COMMAND_MASTER     0x0004
#define PCI_COMMAND_NO_INTX    0x0400
#define PCI_STATUS_CAPS        0x0010
#define PCI_HEADER_MULTI       0x80   /* the device has more than one function */

/* Capabilities. */
#define PCI_CAP_MSI            0x05
#define PCI_CAP_VENDOR         0x09
#define PCI_CAP_EXPRESS        0x10
#define PCI_CAP_MSIX           0x11

/* Class and subclass, as in pci_device.class_code >> 8. */
#define PCI_CLASS_BRIDGE_PCI   0x0604

#define PCI_NUM_BARS 6

/* A range of addresses that the device answers to. */
struct pci_bar {
    u64 base;              /* physical address, or the first port */
    u64 size;              /* 0 if there is none */
    bool is_io;
};

struct pci_driver;

enum pci_irq_kind { PCI_IRQ_NONE, PCI_IRQ_LINE, PCI_IRQ_MSI, PCI_IRQ_MSIX };

struct pci_device {
    u8 bus, slot, func;
    u8 irq_line;           /* of the PIC, as the firmware has set it up */
    u8 irq_vector;         /* of its messages */
    enum pci_irq_kind irq_kind;         /* how it interrupts now */
    u16 vendor, device;
    u16 subsystem_vendor, subsystem;
    u32 class_code;        /* class << 16 | subclass << 8 | interface */
    u8 revision;
    struct pci_bar bars[PCI_NUM_BARS];
    const struct pci_driver *driver;    /* NULL if none has taken it */
    void *driver_data;
    struct list_head list;
};

#define PCI_ANY 0xFFFF

/* Which devices a driver is for. A list ends with an entry of zeros. */
struct pci_id {
    u16 vendor, device;    /* or PCI_ANY */
    u32 class_code;        /* compared in the bits of class_mask */
    u32 class_mask;
};

struct pci_driver {
    const char *name;
    const struct pci_id *ids;
    /* Take over the device. A negative errno leaves it for other drivers. */
    int (*probe)(struct pci_device *dev);
    /* Stop the device and forget it. Not needed if the driver is never unregistered. */
    void (*remove)(struct pci_device *dev);
};

/*
 * In a module, after the list of its driver: load the module if there is such a device.
 * tools/modules_index.py reads the lists.
 */
#ifdef MODULE
#define MODULE_PCI_TABLE(list) \
    extern __typeof__(list) __pci_ids __attribute__((alias(#list)))
#else
#define MODULE_PCI_TABLE(list) struct pci_id
#endif

/* Offer all devices without a driver to this one. `drv` has to stay valid. */
void pci_register_driver(const struct pci_driver *drv);
void pci_unregister_driver(const struct pci_driver *drv);

/* Whether there is a device like this that has no driver. */
bool pci_has_free_device(const struct pci_id *id);

/*
 * Call `fn` for each interrupt of the device, with a message if it can send one. With a
 * line it is also called for other devices, so it has to ask its own. After pci_enable().
 */
int pci_irq_request(struct pci_device *dev, irq_fn fn, void *arg, const char *name);
/* When this returns, `fn` will not be called any more. */
void pci_irq_free(struct pci_device *dev, void *arg);

/* Access to the configuration space. `reg` is aligned to the size of the access. */
u8 pci_read8(const struct pci_device *dev, unsigned reg);
u16 pci_read16(const struct pci_device *dev, unsigned reg);
u32 pci_read32(const struct pci_device *dev, unsigned reg);
void pci_write8(const struct pci_device *dev, unsigned reg, u8 value);
void pci_write16(const struct pci_device *dev, unsigned reg, u16 value);
void pci_write32(const struct pci_device *dev, unsigned reg, u32 value);

/* The position of the next capability `id` after the one at `after`, or the first one
 * if that is 0. Returns 0 if there is none. */
unsigned pci_find_capability(const struct pci_device *dev, u8 id, unsigned after);

/* Let the device answer to its addresses and access memory by itself. */
void pci_enable(const struct pci_device *dev);

/* Map part of a memory BAR, uncached. NULL if it does not have that range. Undo it
 * with mmio_unmap(). */
volatile void *pci_map_bar(const struct pci_device *dev, unsigned bar, u64 offset,
                           size_t size);

#endif
