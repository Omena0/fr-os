/*
 * nvme.c - NVM Express, the solid-state disks of current PCs.
 *
 * The host writes commands to a queue in memory and tells the controller how many there are
 * (the doorbell); answers come in a second queue. There is one pair of queues to manage the
 * controller and one for the disks. As with the other disks there is one command at a time,
 * and its end is polled for, because the filesystems hold a spinlock while they wait.
 */
#include <block.h>
#include <io.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <list.h>
#include <module.h>
#include <pci.h>
#include <pmm.h>
#include <spinlock.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <wait.h>

MODULE_DESCRIPTION("NVM Express disks");

KLOG_SUBSYSTEM("nvme");

/* ----------------------------------------------------------- registers ----- */

#define REG_CAPABILITIES    0x00        /* 64 bits */
#define   CAP_MAX_ENTRIES(c)  (((c) & 0xFFFF) + 1)
#define   CAP_TIMEOUT_US(c)   (((c) >> 24 & 0xFF) * 500000)
#define   CAP_STRIDE(c)       (4u << ((c) >> 32 & 0xF))
#define   CAP_MIN_PAGE(c)     ((c) >> 48 & 0xF)     /* 0 is 4096 bytes */
#define REG_CONFIG          0x14
#define   CONFIG_ENABLE       (1u << 0)
#define   CONFIG_SHUTDOWN     (1u << 14)
#define   CONFIG_ENTRY_SIZES  (6u << 16 | 4u << 20)     /* 64 and 16 bytes, as powers of 2 */
#define REG_STATUS          0x1C
#define   STATUS_READY        (1u << 0)
#define   STATUS_FATAL        (1u << 1)
#define   STATUS_SHUTDOWN     (3u << 2)
#define   STATUS_SHUTDOWN_DONE (2u << 2)
#define REG_ADMIN_SIZES     0x24
#define REG_ADMIN_COMMANDS  0x28        /* 64 */
#define REG_ADMIN_ANSWERS   0x30        /* 64 */
#define REG_DOORBELLS       0x1000
#define REGISTERS_SIZE      0x2000

/* ------------------------------------------------------------ commands ----- */

enum { QUEUE_ADMIN, QUEUE_DISK, QUEUES };

enum admin_command {
    ADMIN_CREATE_COMMANDS = 0x01,
    ADMIN_CREATE_ANSWERS = 0x05,
    ADMIN_IDENTIFY = 0x06,
    ADMIN_SET_FEATURE = 0x09,
};

enum disk_command { DISK_FLUSH = 0x00, DISK_WRITE = 0x01, DISK_READ = 0x02 };

enum identify { IDENTIFY_DISK = 0, IDENTIFY_CONTROLLER = 1, IDENTIFY_DISK_LIST = 2 };

#define FEATURE_QUEUES      7u
#define QUEUE_CONTIGUOUS    1u

struct command {
    u8 opcode, flags;
    u16 id;
    u32 disk;
    u64 reserved, metadata;
    u64 page, more_pages;       /* the second page, or a list of all others */
    u32 argument[6];
};

struct answer {
    u32 result, reserved;
    u16 head, queue, id;
    u16 status;                 /* bit 0 changes each time the queue starts again */
};

_Static_assert(sizeof(struct command) == 64 && sizeof(struct answer) == 16, "by the standard");

/* In the answers to ADMIN_IDENTIFY. */
#define CONTROLLER_MAX_TRANSFER 77      /* in pages, as a power of 2, and 0 is any */
#define CONTROLLER_WRITE_CACHE  525
#define DISK_BLOCKS             0       /* 64 bits */
#define DISK_FORMAT             26
#define   FORMAT_HAS_METADATA     (1u << 4)     /* in between the blocks */
#define DISK_ATTRIBUTES         99
#define   DISK_IS_PROTECTED       (1u << 0)
#define DISK_FORMATS            128     /* 32 bits for each */
#define   FORMAT_BLOCK_SHIFT(f)   ((f) >> 16 & 0xFF)

#define QUEUE_ENTRIES       64u         /* of both, which take a page at most */
#define MAX_TRANSFER        (256u * 1024)
#define ADMIN_TIMEOUT_US    (10 * 1000000ull)
/* As in virtio_blk.c: an SSD can take its time to clean up. */
#define DISK_TIMEOUT_US     (30 * 1000000ull)
#define FLUSH_TIMEOUT_US    (120 * 1000000ull)

/* -------------------------------------------------------------- driver ----- */

struct queue {
    volatile struct command *commands;
    volatile struct answer *answers;
    unsigned entries, tail, head;
    u16 phase;                  /* of an answer that is new */
};

/* The pages that a controller has with us. */
enum { PAGE_COMMANDS = 0, PAGE_ANSWERS = QUEUES, PAGE_LIST = 2 * QUEUES, PAGE_BUFFER, PAGES };

struct nvme {
    struct pci_device *pci;
    volatile u8 *regs;
    u64 capabilities;
    struct page *pages[PAGES];
    struct queue queues[QUEUES];
    unsigned number;
    u32 max_transfer;
    bool write_cache;
    bool dead;                  /* it stopped answering and was turned off */
    spinlock_t lock;
    struct list_head disks;
};

/* A "namespace": a controller can show several disks. */
struct disk {
    struct block_device block;
    struct nvme *nvme;
    u32 id;
    unsigned sectors_shift;     /* a block of it has this many sectors, as a power of 2 */
    char name[16];
    struct list_head list;
};

static unsigned controller_count;

static u32 read32(const struct nvme *nvme, unsigned reg)
{
    return *(volatile u32 *)(nvme->regs + reg);
}

static void write32(struct nvme *nvme, unsigned reg, u32 value)
{
    *(volatile u32 *)(nvme->regs + reg) = value;
}

static void write64(struct nvme *nvme, unsigned reg, u64 value)
{
    write32(nvme, reg, (u32)value);
    write32(nvme, reg + 4, (u32)(value >> 32));
}

static phys_addr_t page_address(const struct nvme *nvme, unsigned page)
{
    return page_to_phys(nvme->pages[page]);
}

static void *page_memory(const struct nvme *nvme, unsigned page)
{
    return phys_to_virt(page_address(nvme, page));
}

struct status_wait {
    const struct nvme *nvme;
    u32 mask, value;
};

static bool status_is(void *arg)
{
    const struct status_wait *w = arg;

    return (read32(w->nvme, REG_STATUS) & w->mask) == w->value;
}

static int wait_status(const struct nvme *nvme, u32 mask, u32 value)
{
    struct status_wait wait = { nvme, mask, value };

    return wait_poll(status_is, &wait, CAP_TIMEOUT_US(nvme->capabilities) + 500000) ? 0 : -EIO;
}

/* ------------------------------------------------------------- queues ------ */

static void ring_doorbell(struct nvme *nvme, unsigned queue, bool answers, unsigned value)
{
    write32(nvme, REG_DOORBELLS +
                      (2 * queue + answers) * CAP_STRIDE(nvme->capabilities), value);
}

static void give_up(struct nvme *nvme)
{
    /* It still owns the caller's memory. Only turning it off ends that. */
    klog(KLOG_ERROR, "nvme%u: no answer, giving up the controller", nvme->number);
    write32(nvme, REG_CONFIG, 0);
    wait_status(nvme, STATUS_READY, 0);
    nvme->dead = true;
}

/* Send a command and wait for its end. The caller has the lock, if anybody else could be
 * here. */
static int run(struct nvme *nvme, unsigned queue, const struct command *command, u64 timeout_us)
{
    struct queue *q = &nvme->queues[queue];
    volatile struct answer *answer = &q->answers[q->head];
    u64 start, limit = wait_us_to_tsc(timeout_us);
    u16 status;

    if (nvme->dead)
        return -EIO;
    q->commands[q->tail] = *command;
    q->commands[q->tail].id = (u16)q->tail;
    q->tail = (q->tail + 1) % q->entries;
    ring_doorbell(nvme, queue, false, q->tail);

    for (start = rdtsc(); (answer->status & 1) != q->phase; pause_cpu())
        if (rdtsc() - start > limit || read32(nvme, REG_STATUS) & STATUS_FATAL) {
            give_up(nvme);
            return -EIO;
        }
    status = answer->status >> 1;
    q->head = (q->head + 1) % q->entries;
    if (!q->head)
        q->phase ^= 1;
    ring_doorbell(nvme, queue, true, q->head);
    if (status & 0x7FF) {
        klog(KLOG_WARN, "nvme%u: command %02x failed: %03x", nvme->number, command->opcode,
             status & 0x7FF);
        return -EIO;
    }
    return 0;
}

static void queue_init(struct nvme *nvme, unsigned queue)
{
    nvme->queues[queue] = (struct queue){
        .commands = page_memory(nvme, PAGE_COMMANDS + queue),
        .answers = page_memory(nvme, PAGE_ANSWERS + queue),
        .entries = (unsigned)MIN((u64)QUEUE_ENTRIES, CAP_MAX_ENTRIES(nvme->capabilities)),
        .phase = 1,
    };
}

static int create_disk_queue(struct nvme *nvme)
{
    u32 size;
    int rc;

    queue_init(nvme, QUEUE_DISK);
    size = (nvme->queues[QUEUE_DISK].entries - 1) << 16 | QUEUE_DISK;
    /* One pair, which is 0 here. */
    rc = run(nvme, QUEUE_ADMIN, &(struct command){ .opcode = ADMIN_SET_FEATURE,
                                                   .argument = { FEATURE_QUEUES, 0 } },
             ADMIN_TIMEOUT_US);
    if (rc == 0)
        rc = run(nvme, QUEUE_ADMIN,
                 &(struct command){ .opcode = ADMIN_CREATE_ANSWERS,
                                    .page = page_address(nvme, PAGE_ANSWERS + QUEUE_DISK),
                                    .argument = { size, QUEUE_CONTIGUOUS } },
                 ADMIN_TIMEOUT_US);
    if (rc == 0)
        rc = run(nvme, QUEUE_ADMIN,
                 &(struct command){ .opcode = ADMIN_CREATE_COMMANDS,
                                    .page = page_address(nvme, PAGE_COMMANDS + QUEUE_DISK),
                                    .argument = { size, QUEUE_DISK << 16 | QUEUE_CONTIGUOUS } },
                 ADMIN_TIMEOUT_US);
    return rc;
}

/* ------------------------------------------------------------ requests ----- */

/* Transfer whole blocks of the disk. `data` is aligned to 4 bytes, and is not longer than
 * max_transfer. */
static int transfer_blocks(struct disk *disk, enum disk_command opcode, u64 lba, u32 sectors,
                           const u8 *data)
{
    struct nvme *nvme = disk->nvme;
    u64 *list = page_memory(nvme, PAGE_LIST), block = lba >> disk->sectors_shift;
    size_t length = (size_t)sectors * BLOCK_SECTOR_SIZE;
    struct command command = {
        .opcode = (u8)opcode,
        .disk = disk->id,
        .page = kernel_ptr_to_phys(data),
        .argument = { (u32)block, (u32)(block >> 32), (sectors >> disk->sectors_shift) - 1 },
    };
    size_t at = PAGE_SIZE - ((uintptr_t)data & (PAGE_SIZE - 1));
    unsigned count = 0;

    for (; at < length; at += PAGE_SIZE) {
        list[count] = kernel_ptr_to_phys(data + at);
        if (!list[count++])
            return -EFAULT;
    }
    if (!command.page)
        return -EFAULT;
    command.more_pages = count == 1 ? list[0] : count ? page_address(nvme, PAGE_LIST) : 0;
    return run(nvme, QUEUE_DISK, &command, DISK_TIMEOUT_US);
}

/* A part of one block, or memory that the controller cannot use: through our buffer. */
static int transfer_part(struct disk *disk, enum disk_command opcode, u64 lba, u32 sectors,
                         u8 *data)
{
    u32 per_block = 1u << disk->sectors_shift, offset = (u32)lba & (per_block - 1);
    u8 *buffer = page_memory(disk->nvme, PAGE_BUFFER), *part = buffer + offset * BLOCK_SECTOR_SIZE;
    size_t length = (size_t)sectors * BLOCK_SECTOR_SIZE;
    int rc = 0;

    if (opcode == DISK_READ || sectors < per_block)
        rc = transfer_blocks(disk, DISK_READ, lba - offset, per_block, buffer);
    if (rc < 0)
        return rc;
    if (opcode == DISK_READ) {
        memcpy(data, part, length);
        return 0;
    }
    memcpy(part, data, length);
    return transfer_blocks(disk, DISK_WRITE, lba - offset, per_block, buffer);
}

static int transfer(struct block_device *dev, enum disk_command opcode, u64 lba, u32 count,
                    u8 *data)
{
    struct disk *disk = dev->private;
    u32 per_block = 1u << disk->sectors_shift;
    int rc = 0;

    spinlock_acquire(&disk->nvme->lock);
    while (count && rc == 0) {
        u32 offset = (u32)lba & (per_block - 1), n;

        if (offset || count < per_block || (uintptr_t)data & 3) {
            n = MIN(count, per_block - offset);
            rc = transfer_part(disk, opcode, lba, n, data);
        } else {
            n = MIN(count & ~(per_block - 1), disk->nvme->max_transfer / BLOCK_SECTOR_SIZE);
            rc = transfer_blocks(disk, opcode, lba, n, data);
        }
        lba += n;
        count -= n;
        data += (size_t)n * BLOCK_SECTOR_SIZE;
    }
    spinlock_release(&disk->nvme->lock);
    return rc;
}

static int nvme_read(struct block_device *dev, u64 lba, u32 count, void *data)
{
    return transfer(dev, DISK_READ, lba, count, data);
}

static int nvme_write(struct block_device *dev, u64 lba, u32 count, const void *data)
{
    return transfer(dev, DISK_WRITE, lba, count, (u8 *)(uintptr_t)data);
}

static int nvme_flush(struct block_device *dev)
{
    struct disk *disk = dev->private;
    int rc;

    spinlock_acquire(&disk->nvme->lock);
    rc = run(disk->nvme, QUEUE_DISK, &(struct command){ .opcode = DISK_FLUSH, .disk = disk->id },
             FLUSH_TIMEOUT_US);
    spinlock_release(&disk->nvme->lock);
    return rc;
}

/* --------------------------------------------------------------- disks ----- */

/* The answer is in our buffer. */
static const u8 *identify(struct nvme *nvme, enum identify what, u32 disk)
{
    const struct command command = {
        .opcode = ADMIN_IDENTIFY, .disk = disk,
        .page = page_address(nvme, PAGE_BUFFER), .argument = { what },
    };

    return run(nvme, QUEUE_ADMIN, &command, ADMIN_TIMEOUT_US) < 0
               ? NULL : page_memory(nvme, PAGE_BUFFER);
}

static int add_disk(struct nvme *nvme, u32 id)
{
    const u8 *data = identify(nvme, IDENTIFY_DISK, id);
    struct disk *disk;
    unsigned shift;
    u8 format;
    u32 layout;
    int rc;

    if (!data)
        return -EIO;
    format = data[DISK_FORMAT];
    layout = ((const u32 *)(data + DISK_FORMATS))[(format & 0xF) | (format >> 1 & 0x30)];
    shift = FORMAT_BLOCK_SHIFT(layout);
    if (shift < 9 || shift > PAGE_SHIFT || (format & FORMAT_HAS_METADATA && layout & 0xFFFF)) {
        klog(KLOG_WARN, "nvme%un%u: a format that is not supported", nvme->number, id);
        return -EOPNOTSUPP;
    }
    disk = kmalloc_zeroed(sizeof(*disk));
    if (!disk)
        return -ENOMEM;
    disk->nvme = nvme;
    disk->id = id;
    disk->sectors_shift = shift - 9;
    ksnprintf(disk->name, sizeof(disk->name), "nvme%un%u", nvme->number, id);
    disk->block = (struct block_device){
        .owner = THIS_MODULE,
        .name = disk->name,
        .sectors = *(const u64 *)(data + DISK_BLOCKS) << disk->sectors_shift,
        .read = nvme_read,
        .write = data[DISK_ATTRIBUTES] & DISK_IS_PROTECTED ? NULL : nvme_write,
        .flush = nvme->write_cache ? nvme_flush : NULL,
        .private = disk,
    };
    rc = block_register(&disk->block);
    if (rc < 0) {
        kfree(disk, sizeof(*disk));
        return rc;
    }
    list_add_tail(&disk->list, &nvme->disks);
    return 0;
}

static int add_disks(struct nvme *nvme)
{
    u32 ids[BLOCK_MAX_DEVICES];
    const u8 *list = identify(nvme, IDENTIFY_DISK_LIST, 0);

    if (!list)
        return -EIO;
    memcpy(ids, list, sizeof(ids));
    for (size_t i = 0; i < ARRAY_SIZE(ids) && ids[i]; i++)
        add_disk(nvme, ids[i]);
    return 0;
}

/* ---------------------------------------------------------- controller ----- */

static int start_controller(struct nvme *nvme)
{
    u32 size;
    int rc;

    write32(nvme, REG_CONFIG, 0);
    rc = wait_status(nvme, STATUS_READY, 0);
    if (rc < 0)
        return rc;
    queue_init(nvme, QUEUE_ADMIN);
    size = nvme->queues[QUEUE_ADMIN].entries - 1;
    write32(nvme, REG_ADMIN_SIZES, size << 16 | size);
    write64(nvme, REG_ADMIN_COMMANDS, page_address(nvme, PAGE_COMMANDS + QUEUE_ADMIN));
    write64(nvme, REG_ADMIN_ANSWERS, page_address(nvme, PAGE_ANSWERS + QUEUE_ADMIN));
    write32(nvme, REG_CONFIG, CONFIG_ENTRY_SIZES | CONFIG_ENABLE);
    return wait_status(nvme, STATUS_READY | STATUS_FATAL, STATUS_READY);
}

static int nvme_setup(struct nvme *nvme)
{
    const u8 *data;
    int rc;

    pci_enable(nvme->pci);
    nvme->regs = pci_map_bar(nvme->pci, 0, 0, REGISTERS_SIZE);
    if (!nvme->regs)
        return -ENODEV;
    nvme->capabilities = read32(nvme, REG_CAPABILITIES) |
                         (u64)read32(nvme, REG_CAPABILITIES + 4) << 32;
    /* Our doorbells are in what is mapped with any stride up to 1024. */
    if (CAP_MIN_PAGE(nvme->capabilities) || CAP_STRIDE(nvme->capabilities) > 1024)
        return -EOPNOTSUPP;
    for (unsigned i = 0; i < PAGES; i++) {
        nvme->pages[i] = pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO);
        if (!nvme->pages[i])
            return -ENOMEM;
    }
    rc = start_controller(nvme);
    if (rc < 0)
        return rc;
    data = identify(nvme, IDENTIFY_CONTROLLER, 0);
    if (!data)
        return -EIO;
    nvme->write_cache = data[CONTROLLER_WRITE_CACHE] & 1;
    nvme->max_transfer = MAX_TRANSFER;
    if (data[CONTROLLER_MAX_TRANSFER] && data[CONTROLLER_MAX_TRANSFER] < 6)
        nvme->max_transfer = PAGE_SIZE << data[CONTROLLER_MAX_TRANSFER];
    rc = create_disk_queue(nvme);
    return rc < 0 ? rc : add_disks(nvme);
}

static void nvme_free(struct nvme *nvme)
{
    struct disk *disk, *next;

    list_for_each_entry_safe(disk, next, &nvme->disks, list) {
        block_unregister(&disk->block);
        kfree(disk, sizeof(*disk));
    }
    if (nvme->regs) {
        if (!nvme->dead && read32(nvme, REG_STATUS) & STATUS_READY) {
            write32(nvme, REG_CONFIG, read32(nvme, REG_CONFIG) | CONFIG_SHUTDOWN);
            wait_status(nvme, STATUS_SHUTDOWN, STATUS_SHUTDOWN_DONE);
        }
        write32(nvme, REG_CONFIG, 0);
        wait_status(nvme, STATUS_READY, 0);
        mmio_unmap(nvme->regs, REGISTERS_SIZE);
    }
    for (unsigned i = 0; i < PAGES; i++)
        if (nvme->pages[i])
            pmm_free_pages(nvme->pages[i], 0);
    kfree(nvme, sizeof(*nvme));
}

static int nvme_probe(struct pci_device *pci)
{
    struct nvme *nvme = kmalloc_zeroed(sizeof(*nvme));
    int rc;

    if (!nvme)
        return -ENOMEM;
    nvme->pci = pci;
    nvme->number = controller_count;
    list_init(&nvme->disks);
    rc = nvme_setup(nvme);
    if (rc < 0) {
        klog(KLOG_WARN, "nvme%u: error %d", nvme->number, -rc);
        nvme_free(nvme);
        return rc;
    }
    controller_count++;
    pci->driver_data = nvme;
    return 0;
}

static void nvme_remove(struct pci_device *pci)
{
    nvme_free(pci->driver_data);
}

static const struct pci_id ids[] = {
    { .vendor = PCI_ANY, .device = PCI_ANY, .class_code = 0x010802, .class_mask = 0xFFFFFF },
    { 0 },
};
MODULE_PCI_TABLE(ids);

static const struct pci_driver driver = {
    .name = "nvme", .ids = ids, .probe = nvme_probe, .remove = nvme_remove,
};

static int nvme_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

static void nvme_exit(void)
{
    pci_unregister_driver(&driver);
}

module_init(nvme_init);
module_exit(nvme_exit);
