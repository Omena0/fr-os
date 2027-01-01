/*
 * ahci.c - SATA disks, through the controller interface of Intel that all PCs use (AHCI).
 *
 * A controller has up to 32 ports with a disk each. A port reads commands from a list in
 * memory; each has a table with the command for the disk and the pieces of memory for the
 * data. We use the first place in the list only, and poll for its end, for the same reason
 * as in virtio_blk.c.
 */
#include <block.h>
#include <io.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <pci.h>
#include <pmm.h>
#include <spinlock.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <wait.h>

MODULE_DESCRIPTION("SATA disks (AHCI)");

KLOG_SUBSYSTEM("ahci");

/* ----------------------------------------------------------- registers ----- */

#define AHCI_BAR            5
#define REGISTERS_SIZE      0x1100     /* with all 32 ports */

#define REG_CAPABILITIES    0x00
#define   CAP_64_BIT          (1u << 31)
#define REG_CONTROL         0x04
#define   CONTROL_RESET       (1u << 0)
#define   CONTROL_AHCI        (1u << 31)
#define REG_PORTS           0x0C        /* a bit for each that exists */
#define REG_CAPABILITIES2   0x24
#define   CAP2_HANDOFF        (1u << 0)
#define REG_HANDOFF         0x28
#define   HANDOFF_FIRMWARE    (1u << 0)
#define   HANDOFF_SYSTEM      (1u << 1)

#define PORT(n)             (0x100 + 0x80 * (n))
#define PORT_LIST           0x00        /* 64 bits, and so is the next */
#define PORT_RECEIVED       0x08
#define PORT_IRQ_STATUS     0x10
#define   IRQ_ERRORS          0x78000000u       /* of the disk, the memory and the link */
#define PORT_IRQ_ENABLE     0x14
#define PORT_COMMAND        0x18
#define   COMMAND_START       (1u << 0)
#define   COMMAND_SPIN_UP     (1u << 1)
#define   COMMAND_POWER       (1u << 2)
#define   COMMAND_RECEIVE     (1u << 4)
#define   COMMAND_RECEIVING   (1u << 14)
#define   COMMAND_RUNNING     (1u << 15)
#define PORT_TASK           0x20
#define   TASK_BUSY           0x88              /* busy, or wants data */
#define   TASK_ERROR          0x01
#define PORT_SIGNATURE      0x24
#define   SIGNATURE_DISK      0x00000101u
#define PORT_LINK_STATUS    0x28
#define   LINK_MASK           0xFu
#define   LINK_UP             0x3u
#define PORT_LINK_CONTROL   0x2C
#define   LINK_RESET          0x1u
#define PORT_LINK_ERRORS    0x30
#define PORT_ISSUE          0x38

/* -------------------------------------------------------------- memory ----- */

struct command_header {
    u32 flags;                  /* the length of the command in words, and below */
    u32 transferred;
    u64 table;
    u32 reserved[4];
};

#define HEADER_COMMAND_WORDS 5u
#define HEADER_WRITE         (1u << 6)
#define HEADER_PIECES(n)     ((n) << 16)

struct piece {
    u64 address;
    u32 reserved;
    u32 last;                   /* the length less 1 */
};

#define MAX_PIECES 128u

/* A page that a port and its driver share. */
struct port_memory {
    struct command_header list[32];     /* aligned to 1024 bytes */
    u8 received[256];                   /* to 256 */
    struct {
        u8 command[128];
        struct piece pieces[MAX_PIECES];
    } table;                            /* to 128 */
};

_Static_assert(offsetof(struct port_memory, received) == 1024 &&
               offsetof(struct port_memory, table) % 128 == 0 &&
               sizeof(struct port_memory) <= PAGE_SIZE, "the controller wants that");

/* ------------------------------------------------------------ commands ----- */

enum ata_command {
    ATA_READ = 0xC8, ATA_READ_48 = 0x25,
    ATA_WRITE = 0xCA, ATA_WRITE_48 = 0x35,
    ATA_FLUSH = 0xE7, ATA_FLUSH_48 = 0xEA,
    ATA_IDENTIFY = 0xEC,
};

#define FIS_TO_DISK     0x27
#define FIS_IS_COMMAND  0x80
#define DEVICE_LBA      0x40

/* In the answer to ATA_IDENTIFY, in words of 16 bits. */
#define ID_SECTORS_28       60
#define ID_COMMANDS         83
#define   ID_HAS_48_BITS      (1u << 10)
#define ID_SECTORS_48       100
#define ID_SECTOR_SIZE      106
#define   ID_SIZE_IS_VALID    0x4000u   /* in the mask of 0xC000 */
#define   ID_LARGE_SECTORS    (1u << 12)

#define MAX_TRANSFER        (256u * 1024)
/* As in ata.c: what the host needs for a write can be far more than for a read. */
#define TIMEOUT_US          (30 * 1000000ull)
#define FLUSH_TIMEOUT_US    (120 * 1000000ull)
#define SPIN_UP_TIMEOUT_US  (30 * 1000000u)
#define PORT_TIMEOUT_US     500000u
#define RESET_TIMEOUT_US    1000000u
#define LINK_TIMEOUT_US     1000000u
#define LINK_DETECT_US      100000u

struct port {
    struct block_device block;
    struct ahci *ahci;
    unsigned number;
    struct page *page, *buffer;
    struct port_memory *memory;
    bool has_48_bits, registered;
    bool dead;                  /* not even a reset of the link helps */
    spinlock_t lock;
    char name[8];
};

struct ahci {
    struct pci_device *pci;
    volatile u8 *regs;
    size_t size;                /* of the registers, of which there can be fewer */
    bool has_64_bits;
    struct port *ports[32];
};

static unsigned disk_count;

static u32 read32(const struct ahci *ahci, unsigned reg)
{
    return *(volatile u32 *)(ahci->regs + reg);
}

static void write32(struct ahci *ahci, unsigned reg, u32 value)
{
    *(volatile u32 *)(ahci->regs + reg) = value;
}

static u32 port_read(const struct port *port, unsigned reg)
{
    return read32(port->ahci, PORT(port->number) + reg);
}

static void port_write(struct port *port, unsigned reg, u32 value)
{
    write32(port->ahci, PORT(port->number) + reg, value);
}

struct register_wait {
    const struct ahci *ahci;
    unsigned reg;
    u32 mask, value;
};

static bool register_is(void *arg)
{
    const struct register_wait *w = arg;

    return (read32(w->ahci, w->reg) & w->mask) == w->value;
}

static bool wait_register(const struct ahci *ahci, unsigned reg, u32 mask, u32 value,
                          u32 timeout_us)
{
    return wait_poll(register_is, &(struct register_wait){ ahci, reg, mask, value },
                     timeout_us);
}

static bool port_wait(const struct port *port, unsigned reg, u32 mask, u32 value, u32 timeout_us)
{
    return wait_register(port->ahci, PORT(port->number) + reg, mask, value, timeout_us);
}

/* --------------------------------------------------------------- ports ----- */

/* The port does not touch memory any more when this returns true. */
static bool port_stop(struct port *port)
{
    port_write(port, PORT_COMMAND, port_read(port, PORT_COMMAND) & ~COMMAND_START);
    if (!port_wait(port, PORT_COMMAND, COMMAND_RUNNING, 0, PORT_TIMEOUT_US))
        return false;
    port_write(port, PORT_COMMAND, port_read(port, PORT_COMMAND) & ~COMMAND_RECEIVE);
    return port_wait(port, PORT_COMMAND, COMMAND_RECEIVING, 0, PORT_TIMEOUT_US);
}

/* Let it receive from the disk, which has to say first what it is. */
static void port_receive(struct port *port)
{
    phys_addr_t memory = page_to_phys(port->page);

    port_write(port, PORT_IRQ_ENABLE, 0);
    port_write(port, PORT_LIST, (u32)memory);
    port_write(port, PORT_LIST + 4, (u32)(memory >> 32));
    memory += offsetof(struct port_memory, received);
    port_write(port, PORT_RECEIVED, (u32)memory);
    port_write(port, PORT_RECEIVED + 4, (u32)(memory >> 32));
    port_write(port, PORT_LINK_ERRORS, ~0u);
    port_write(port, PORT_IRQ_STATUS, ~0u);
    port_write(port, PORT_COMMAND, port_read(port, PORT_COMMAND) | COMMAND_RECEIVE |
                                       COMMAND_SPIN_UP | COMMAND_POWER);
}

static bool port_start(struct port *port, u32 timeout_us)
{
    if (!port_wait(port, PORT_LINK_STATUS, LINK_MASK, LINK_UP, LINK_TIMEOUT_US))
        return false;
    port_write(port, PORT_LINK_ERRORS, ~0u);
    if (!port_wait(port, PORT_TASK, TASK_BUSY, 0, timeout_us))
        return false;
    port_write(port, PORT_COMMAND, port_read(port, PORT_COMMAND) | COMMAND_START);
    return true;
}

/* After an error the port has stopped. If the disk did not get over it, reset the link. */
static void port_recover(struct port *port)
{
    bool stopped = port_stop(port);

    if (!stopped || port_read(port, PORT_TASK) & TASK_BUSY) {
        port_write(port, PORT_LINK_CONTROL, LINK_RESET);
        wait_spin_us(1000);
        port_write(port, PORT_LINK_CONTROL, 0);
        stopped = port_stop(port);
    }
    port_receive(port);
    if (stopped && port_start(port, SPIN_UP_TIMEOUT_US))
        return;
    klog(KLOG_ERROR, "%s: no answer, giving up the disk", port->name);
    port->dead = true;
}

/* ------------------------------------------------------------ requests ----- */

/* Run a command with the `pieces` in the table. */
static int run(struct port *port, enum ata_command code, u64 lba, u32 sectors, unsigned pieces)
{
    struct port_memory *memory = port->memory;
    u8 *fis = memory->table.command;
    bool is_48 = code == ATA_READ_48 || code == ATA_WRITE_48 || code == ATA_FLUSH_48;
    bool write = code == ATA_WRITE || code == ATA_WRITE_48;
    bool flush = code == ATA_FLUSH || code == ATA_FLUSH_48;
    u64 start, limit = wait_us_to_tsc(flush ? FLUSH_TIMEOUT_US : TIMEOUT_US);
    bool late = false;

    if (port->dead)
        return -EIO;
    memset(fis, 0, 20);
    fis[0] = FIS_TO_DISK;
    fis[1] = FIS_IS_COMMAND;
    fis[2] = (u8)code;
    fis[4] = (u8)lba;
    fis[5] = (u8)(lba >> 8);
    fis[6] = (u8)(lba >> 16);
    fis[7] = DEVICE_LBA | (is_48 ? 0 : (u8)(lba >> 24 & 0xF));
    fis[8] = is_48 ? (u8)(lba >> 24) : 0;
    fis[9] = (u8)(lba >> 32);
    fis[10] = (u8)(lba >> 40);
    fis[12] = (u8)sectors;
    fis[13] = is_48 ? (u8)(sectors >> 8) : 0;
    memory->list[0] = (struct command_header){
        .flags = HEADER_COMMAND_WORDS | (write ? HEADER_WRITE : 0) | HEADER_PIECES(pieces),
        .table = page_to_phys(port->page) + offsetof(struct port_memory, table),
    };

    port_write(port, PORT_IRQ_STATUS, ~0u);
    __asm__ volatile("" ::: "memory");
    port_write(port, PORT_ISSUE, 1);
    for (start = rdtsc(); port_read(port, PORT_ISSUE) & 1; pause_cpu()) {
        late = rdtsc() - start > limit;
        if (late || port_read(port, PORT_IRQ_STATUS) & IRQ_ERRORS)
            break;
    }
    if (late || port_read(port, PORT_IRQ_STATUS) & IRQ_ERRORS ||
        port_read(port, PORT_TASK) & TASK_ERROR) {
        klog(KLOG_WARN, "%s: command %02x %s", port->name, code, late ? "takes too long" : "failed");
        port_recover(port);
        return -EIO;
    }
    return 0;
}

/* The pieces of memory that `data` is in. 0 if the controller cannot reach one of them. */
static unsigned describe(struct port *port, const u8 *data, size_t length)
{
    struct piece *pieces = port->memory->table.pieces;
    unsigned count = 0;

    if ((uintptr_t)data & 1)
        return 0;
    for (size_t done = 0, n; done < length; done += n) {
        phys_addr_t address = kernel_ptr_to_phys(data + done);

        n = MIN(length - done, PAGE_SIZE - ((uintptr_t)(data + done) & (PAGE_SIZE - 1)));
        if (!address || (!port->ahci->has_64_bits && (address + n) >> 32))
            return 0;
        if (count && pieces[count - 1].address + pieces[count - 1].last + 1 == address)
            pieces[count - 1].last += (u32)n;
        else
            pieces[count++] = (struct piece){ .address = address, .last = (u32)n - 1 };
    }
    return count;
}

static int transfer(struct block_device *dev, enum ata_command code, u64 lba, u32 count, u8 *data)
{
    struct port *port = dev->private;
    u8 *buffer = phys_to_virt(page_to_phys(port->buffer));
    bool write = code == ATA_WRITE || code == ATA_WRITE_48;
    u32 most = port->has_48_bits ? MAX_TRANSFER / BLOCK_SECTOR_SIZE : 128;
    int rc = 0;

    spinlock_acquire(&port->lock);
    while (count && rc == 0) {
        u32 n = MIN(count, most);
        size_t length = (size_t)n * BLOCK_SECTOR_SIZE;
        unsigned pieces = describe(port, data, length);
        bool direct = pieces != 0;

        if (!direct) {
            n = MIN(count, (u32)(PAGE_SIZE / BLOCK_SECTOR_SIZE));
            length = (size_t)n * BLOCK_SECTOR_SIZE;
            pieces = describe(port, buffer, length);
            if (write)
                memcpy(buffer, data, length);
        }
        rc = run(port, code, lba, n, pieces);
        if (rc == 0 && !direct && !write)
            memcpy(data, buffer, length);
        lba += n;
        count -= n;
        data += length;
    }
    spinlock_release(&port->lock);
    return rc;
}

static int ahci_read(struct block_device *dev, u64 lba, u32 count, void *data)
{
    const struct port *port = dev->private;

    return transfer(dev, port->has_48_bits ? ATA_READ_48 : ATA_READ, lba, count, data);
}

static int ahci_write(struct block_device *dev, u64 lba, u32 count, const void *data)
{
    const struct port *port = dev->private;

    return transfer(dev, port->has_48_bits ? ATA_WRITE_48 : ATA_WRITE, lba, count,
                    (u8 *)(uintptr_t)data);
}

static int ahci_flush(struct block_device *dev)
{
    struct port *port = dev->private;
    int rc;

    spinlock_acquire(&port->lock);
    rc = run(port, port->has_48_bits ? ATA_FLUSH_48 : ATA_FLUSH, 0, 0, 0);
    spinlock_release(&port->lock);
    return rc;
}

/* --------------------------------------------------------------- disks ----- */

static int add_disk(struct port *port)
{
    const u8 *buffer = phys_to_virt(page_to_phys(port->buffer));
    u16 id[256];
    u64 sectors;
    int rc;

    if (port_read(port, PORT_SIGNATURE) != SIGNATURE_DISK)
        return -ENODEV;         /* a CD drive, for example */
    rc = run(port, ATA_IDENTIFY, 0, 0, describe(port, buffer, sizeof(id)));
    if (rc < 0)
        return rc;
    memcpy(id, buffer, sizeof(id));
    if ((id[ID_SECTOR_SIZE] & 0xC000) == ID_SIZE_IS_VALID &&
        id[ID_SECTOR_SIZE] & ID_LARGE_SECTORS) {
        klog(KLOG_WARN, "port %u: sectors that are not 512 bytes", port->number);
        return -EOPNOTSUPP;
    }
    port->has_48_bits = id[ID_COMMANDS] & ID_HAS_48_BITS;
    if (port->has_48_bits)
        memcpy(&sectors, &id[ID_SECTORS_48], sizeof(sectors));
    else
        sectors = id[ID_SECTORS_28] | (u32)id[ID_SECTORS_28 + 1] << 16;
    ksnprintf(port->name, sizeof(port->name), "sd%c", 'a' + disk_count);
    port->block = (struct block_device){
        .owner = THIS_MODULE,
        .name = port->name,
        .sectors = sectors,
        .read = ahci_read,
        .write = ahci_write,
        .flush = ahci_flush,
        .private = port,
    };
    rc = block_register(&port->block);
    if (rc == 0) {
        port->registered = true;
        disk_count++;
    }
    return rc;
}

/* ---------------------------------------------------------- controller ----- */

static void port_free(struct port *port)
{
    if (port->registered)
        block_unregister(&port->block);
    if (port->page && !port_stop(port))
        /* It may still write there. */
        klog(KLOG_ERROR, "port %u does not stop, and keeps its memory", port->number);
    else if (port->page)
        pmm_free_pages(port->page, 0);
    if (port->buffer)
        pmm_free_pages(port->buffer, 0);
    kfree(port, sizeof(*port));
}

static struct port *port_create(struct ahci *ahci, unsigned number)
{
    /* With 32 bits it could reach more than GFP_DMA, but there is no zone for that. */
    unsigned flags = GFP_KERNEL | GFP_ZERO | (ahci->has_64_bits ? 0 : GFP_DMA);
    struct port *port = kmalloc_zeroed(sizeof(*port));

    if (!port)
        return NULL;
    port->ahci = ahci;
    port->number = number;
    ksnprintf(port->name, sizeof(port->name), "port%u", number);
    port->buffer = pmm_alloc_pages(0, flags);
    if (port->buffer && port_stop(port))
        port->page = pmm_alloc_pages(0, flags);
    if (!port->page) {
        port_free(port);
        return NULL;
    }
    port->memory = phys_to_virt(page_to_phys(port->page));
    port_receive(port);
    return port;
}

static int reset(struct ahci *ahci)
{
    if (read32(ahci, REG_CAPABILITIES2) & CAP2_HANDOFF) {
        write32(ahci, REG_HANDOFF, read32(ahci, REG_HANDOFF) | HANDOFF_SYSTEM);
        wait_register(ahci, REG_HANDOFF, HANDOFF_FIRMWARE, 0, RESET_TIMEOUT_US);
    }
    write32(ahci, REG_CONTROL, CONTROL_AHCI);
    write32(ahci, REG_CONTROL, CONTROL_AHCI | CONTROL_RESET);
    if (!wait_register(ahci, REG_CONTROL, CONTROL_RESET, 0, RESET_TIMEOUT_US))
        return -EIO;
    write32(ahci, REG_CONTROL, CONTROL_AHCI);
    return 0;
}

static int ahci_setup(struct ahci *ahci)
{
    u32 exists;
    int rc;

    pci_enable(ahci->pci);
    ahci->size = MIN((size_t)REGISTERS_SIZE, (size_t)ahci->pci->bars[AHCI_BAR].size);
    ahci->regs = pci_map_bar(ahci->pci, AHCI_BAR, 0, ahci->size);
    if (!ahci->regs)
        return -ENODEV;
    rc = reset(ahci);
    if (rc < 0)
        return rc;
    ahci->has_64_bits = read32(ahci, REG_CAPABILITIES) & CAP_64_BIT;
    exists = read32(ahci, REG_PORTS);
    for (unsigned i = 0; i < 32; i++)
        if (exists & 1u << i && PORT(i + 1) <= ahci->size)
            ahci->ports[i] = port_create(ahci, i);
    /* All disks start at the same time, and ports without one say nothing. */
    wait_spin_us(LINK_DETECT_US);
    for (unsigned i = 0; i < 32; i++) {
        struct port *port = ahci->ports[i];

        if (!port)
            continue;
        if (!(port_read(port, PORT_LINK_STATUS) & LINK_MASK) ||
            !port_start(port, SPIN_UP_TIMEOUT_US) || add_disk(port) < 0) {
            port_free(port);
            ahci->ports[i] = NULL;
        }
    }
    return 0;
}

static void ahci_free(struct ahci *ahci)
{
    for (unsigned i = 0; i < 32; i++)
        if (ahci->ports[i])
            port_free(ahci->ports[i]);
    if (ahci->regs)
        mmio_unmap(ahci->regs, ahci->size);
    kfree(ahci, sizeof(*ahci));
}

static int ahci_probe(struct pci_device *pci)
{
    struct ahci *ahci = kmalloc_zeroed(sizeof(*ahci));
    int rc;

    if (!ahci)
        return -ENOMEM;
    ahci->pci = pci;
    rc = ahci_setup(ahci);
    if (rc < 0) {
        klog(KLOG_WARN, "error %d", -rc);
        ahci_free(ahci);
        return rc;
    }
    pci->driver_data = ahci;
    return 0;
}

static void ahci_remove(struct pci_device *pci)
{
    ahci_free(pci->driver_data);
}

static const struct pci_id ids[] = {
    { .vendor = PCI_ANY, .device = PCI_ANY, .class_code = 0x010601, .class_mask = 0xFFFFFF },
    { 0 },
};
MODULE_PCI_TABLE(ids);

static const struct pci_driver driver = {
    .name = "ahci", .ids = ids, .probe = ahci_probe, .remove = ahci_remove,
};

static int ahci_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

static void ahci_exit(void)
{
    pci_unregister_driver(&driver);
}

module_init(ahci_init);
module_exit(ahci_exit);
