/*
 * pci.c - finding PCI devices, and their configuration space.
 *
 * The configuration space is accessed through two I/O ports, which every PC has and
 * which reach the first 256 bytes of a function. PCI Express has 4096 bytes, mapped at
 * an address that only ACPI tells. config_read() and config_write() are the place for
 * that; nothing else depends on how the space is reached.
 *
 * The firmware has already numbered the buses and given every BAR an address. Both
 * are used as they are.
 */
#include <io.h>
#include <klog.h>
#include <module.h>
#include <pci.h>
#include <spinlock.h>
#include <vmm.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("pci");

#define CONFIG_ADDRESS 0xCF8
#define CONFIG_DATA    0xCFC
#define CONFIG_ENABLE  0x80000000u
#define CONFIG_SIZE    256u

#define SLOTS_PER_BUS   32
#define FUNCS_PER_SLOT  8

#define BAR_IO          0x1u
#define BAR_TYPE_MASK   0x6u
#define BAR_TYPE_64     0x4u
#define BAR_IO_FLAGS    0x3u
#define BAR_MEM_FLAGS   0xFu

static struct list_head devices = LIST_HEAD_INIT(devices);

/* ------------------------------------------------- configuration space ------ */

/* The address port is shared by every access. */
static spinlock_t config_lock = SPINLOCK_INIT;

static void config_select(const struct pci_device *dev, unsigned reg)
{
    outl(CONFIG_ADDRESS, CONFIG_ENABLE | (u32)dev->bus << 16 |
                         (u32)dev->slot << 11 | (u32)dev->func << 8 | (reg & ~3u));
}

static u32 config_read(const struct pci_device *dev, unsigned reg, unsigned size)
{
    u16 port = (u16)(CONFIG_DATA + (reg & 3));
    u32 value;
    u64 flags;

    if (reg + size > CONFIG_SIZE)
        return ~0u;             /* what a device that is not there answers */
    flags = spinlock_irqsave(&config_lock);
    config_select(dev, reg);
    value = size == 1 ? inb(port) : size == 2 ? inw(port) : inl(port);
    spinlock_unlock_irqrestore(&config_lock, flags);
    return value;
}

static void config_write(const struct pci_device *dev, unsigned reg, unsigned size,
                         u32 value)
{
    u16 port = (u16)(CONFIG_DATA + (reg & 3));
    u64 flags;

    if (reg + size > CONFIG_SIZE)
        return;
    flags = spinlock_irqsave(&config_lock);
    config_select(dev, reg);
    if (size == 1)
        outb(port, (u8)value);
    else if (size == 2)
        outw(port, (u16)value);
    else
        outl(port, value);
    spinlock_unlock_irqrestore(&config_lock, flags);
}

u8 pci_read8(const struct pci_device *dev, unsigned reg)
{
    return (u8)config_read(dev, reg, 1);
}
EXPORT_SYMBOL(pci_read8);

u16 pci_read16(const struct pci_device *dev, unsigned reg)
{
    return (u16)config_read(dev, reg, 2);
}
EXPORT_SYMBOL(pci_read16);

u32 pci_read32(const struct pci_device *dev, unsigned reg)
{
    return config_read(dev, reg, 4);
}
EXPORT_SYMBOL(pci_read32);

void pci_write8(const struct pci_device *dev, unsigned reg, u8 value)
{
    config_write(dev, reg, 1, value);
}
EXPORT_SYMBOL(pci_write8);

void pci_write16(const struct pci_device *dev, unsigned reg, u16 value)
{
    config_write(dev, reg, 2, value);
}
EXPORT_SYMBOL(pci_write16);

void pci_write32(const struct pci_device *dev, unsigned reg, u32 value)
{
    config_write(dev, reg, 4, value);
}
EXPORT_SYMBOL(pci_write32);

unsigned pci_find_capability(const struct pci_device *dev, u8 id, unsigned after)
{
    unsigned at;

    if (!(pci_read16(dev, PCI_STATUS) & PCI_STATUS_CAPS))
        return 0;
    at = pci_read8(dev, after ? after + 1 : PCI_CAPABILITIES) & ~3u;
    /* A broken list could be a loop. It has room for 48 entries. */
    for (int i = 0; at && i < 48; i++) {
        if (pci_read8(dev, at) == id)
            return at;
        at = pci_read8(dev, at + 1) & ~3u;
    }
    return 0;
}
EXPORT_SYMBOL(pci_find_capability);

/* ------------------------------------------------- devices ------------------ */

void pci_enable(const struct pci_device *dev)
{
    pci_write16(dev, PCI_COMMAND, pci_read16(dev, PCI_COMMAND) | PCI_COMMAND_IO |
                                  PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
}
EXPORT_SYMBOL(pci_enable);

volatile void *pci_map_bar(const struct pci_device *dev, unsigned bar, u64 offset,
                           size_t size)
{
    const struct pci_bar *b;

    if (bar >= PCI_NUM_BARS)
        return NULL;
    b = &dev->bars[bar];
    if (!b->base || b->is_io || offset > b->size || size > b->size - offset)
        return NULL;
    return mmio_map(b->base + offset, size);
}
EXPORT_SYMBOL(pci_map_bar);

/* Write ones to a BAR and see which of them stay: those are the address bits. */
static u32 bar_probe(const struct pci_device *dev, unsigned reg, u32 *value)
{
    u32 mask;

    *value = pci_read32(dev, reg);
    pci_write32(dev, reg, ~0u);
    mask = pci_read32(dev, reg);
    pci_write32(dev, reg, *value);
    return mask;
}

static void read_bars(struct pci_device *dev, unsigned count)
{
    u16 command = pci_read16(dev, PCI_COMMAND);

    /* The device must not answer to the addresses that the probe puts there. */
    pci_write16(dev, PCI_COMMAND,
                command & (u16)~(PCI_COMMAND_IO | PCI_COMMAND_MEMORY));
    for (unsigned i = 0; i < count; i++) {
        struct pci_bar *bar = &dev->bars[i];
        unsigned reg = PCI_BAR0 + i * 4;
        u32 value, high;
        u64 mask = bar_probe(dev, reg, &value);

        if (!mask)
            continue;
        if (value & BAR_IO) {
            bar->is_io = true;
            bar->base = value & ~BAR_IO_FLAGS;
            /* The upper half may be wired to 0, as there are 65536 ports. */
            bar->size = (u16)(~(mask & ~BAR_IO_FLAGS) + 1);
            continue;
        }
        bar->base = value & ~BAR_MEM_FLAGS;
        mask = (mask & ~(u64)BAR_MEM_FLAGS) | 0xFFFFFFFF00000000ull;
        if ((value & BAR_TYPE_MASK) == BAR_TYPE_64 && i + 1 < count) {
            mask = (mask & 0xFFFFFFFFu) | (u64)bar_probe(dev, reg + 4, &high) << 32;
            bar->base |= (u64)high << 32;
            i++;        /* the next one is the upper half of this one */
        }
        bar->size = ~mask + 1;
    }
    pci_write16(dev, PCI_COMMAND, command);
}

static void scan_bus(u8 bus);

/* Add a function if there is one. Returns whether there is. */
static bool scan_function(u8 bus, u8 slot, u8 func)
{
    struct pci_device at = { .bus = bus, .slot = slot, .func = func };
    struct pci_device *dev;
    u8 header;

    at.vendor = pci_read16(&at, PCI_VENDOR_ID);
    if (at.vendor == 0xFFFF)
        return false;
    dev = kmalloc_zeroed(sizeof(*dev));
    if (!dev) {
        klog(KLOG_ERROR, "no memory for the device at %02x:%02x.%u", bus, slot, func);
        return true;
    }
    *dev = at;
    dev->device = pci_read16(dev, PCI_DEVICE_ID);
    dev->class_code = pci_read32(dev, PCI_REVISION) >> 8;
    dev->revision = pci_read8(dev, PCI_REVISION);
    dev->irq_line = pci_read8(dev, PCI_INTERRUPT_LINE);
    list_add_tail(&dev->list, &devices);

    header = pci_read8(dev, PCI_HEADER_TYPE) & (u8)~PCI_HEADER_MULTI;
    if (header == 0) {
        dev->subsystem_vendor = pci_read16(dev, PCI_SUBSYSTEM_VENDOR);
        dev->subsystem = pci_read16(dev, PCI_SUBSYSTEM_ID);
        read_bars(dev, PCI_NUM_BARS);
    }
    klog(KLOG_INFO, "%02x:%02x.%u %04x:%04x class %06x", bus, slot, func,
         dev->vendor, dev->device, dev->class_code);

    /* Buses are numbered from the root down, so this ends even if a bridge is not
     * set up and has the number 0. */
    if (header == 1 && dev->class_code >> 8 == PCI_CLASS_BRIDGE_PCI) {
        u8 below = pci_read8(dev, PCI_SECONDARY_BUS);

        if (below > bus)
            scan_bus(below);
    }
    return true;
}

static void scan_bus(u8 bus)
{
    for (u8 slot = 0; slot < SLOTS_PER_BUS; slot++) {
        struct pci_device first = { .bus = bus, .slot = slot };

        if (!scan_function(bus, slot, 0) ||
            !(pci_read8(&first, PCI_HEADER_TYPE) & PCI_HEADER_MULTI))
            continue;
        for (u8 func = 1; func < FUNCS_PER_SLOT; func++)
            scan_function(bus, slot, func);
    }
}

static int pci_init(void)
{
    outl(CONFIG_ADDRESS, CONFIG_ENABLE);
    if (inl(CONFIG_ADDRESS) != CONFIG_ENABLE) {
        klog(KLOG_WARN, "no PCI bus");
        return -ENODEV;
    }
    scan_bus(0);
    return 0;
}

bus_initcall(pci_init);

/* ------------------------------------------------- drivers ------------------ */

static bool id_matches(const struct pci_id *id, const struct pci_device *dev)
{
    return (id->vendor == PCI_ANY || id->vendor == dev->vendor) &&
           (id->device == PCI_ANY || id->device == dev->device) &&
           ((id->class_code ^ dev->class_code) & id->class_mask) == 0;
}

static bool driver_matches(const struct pci_driver *drv, const struct pci_device *dev)
{
    for (const struct pci_id *id = drv->ids; id->vendor; id++)
        if (id_matches(id, dev))
            return true;
    return false;
}

void pci_register_driver(const struct pci_driver *drv)
{
    struct pci_device *dev;

    list_for_each_entry(dev, &devices, list) {
        int rc;

        if (dev->driver || !driver_matches(drv, dev))
            continue;
        rc = drv->probe(dev);
        if (rc == 0)
            dev->driver = drv;
        else
            klog(KLOG_WARN, "%02x:%02x.%u: %s failed with error %d", dev->bus,
                 dev->slot, dev->func, drv->name, -rc);
    }
}
EXPORT_SYMBOL(pci_register_driver);

void pci_unregister_driver(const struct pci_driver *drv)
{
    struct pci_device *dev;

    list_for_each_entry(dev, &devices, list)
        if (dev->driver == drv) {
            drv->remove(dev);
            dev->driver = NULL;
            dev->driver_data = NULL;
        }
}
EXPORT_SYMBOL(pci_unregister_driver);

bool pci_has_free_device(const struct pci_id *id)
{
    struct pci_device *dev;

    list_for_each_entry(dev, &devices, list)
        if (!dev->driver && id_matches(id, dev))
            return true;
    return false;
}
