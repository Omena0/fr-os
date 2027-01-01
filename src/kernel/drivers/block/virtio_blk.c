/*
 * virtio_blk.c - disks that a hypervisor provides.
 *
 * A request is a header that the device reads, the data, and a status byte that it
 * writes. The data goes directly between the disk and the caller's memory. There is
 * one request at a time and its end is polled for, because the filesystems hold a
 * spinlock while they wait for a disk.
 */
#include <block.h>
#include <io.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <pmm.h>
#include <spinlock.h>
#include <virtio.h>
#include <vmm.h>
#include <wait.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("virtio-blk");

#define VIRTIO_BLK_F_SEG_MAX (1ull << 2)
#define VIRTIO_BLK_F_RO      (1ull << 5)
#define VIRTIO_BLK_F_FLUSH   (1ull << 9)

/* Registers of the device. */
struct blk_config {
    u32 capacity[2];            /* in sectors, low half first */
    u32 size_max;
    u32 seg_max;
};

enum blk_request_type {
    REQUEST_READ = 0,
    REQUEST_WRITE = 1,
    REQUEST_FLUSH = 4,
};

struct blk_header {
    u32 type;
    u32 reserved;
    u64 sector;
};

#define STATUS_OK          0
#define STATUS_UNSUPPORTED 2
#define STATUS_PENDING     0xFF         /* ours: the device has not written it */

/* As in ata.c: what the host needs for a write can be far more than for a read. */
#define TIMEOUT_US         (30 * 1000000ull)
#define FLUSH_TIMEOUT_US   (120 * 1000000ull)

/* Pieces of data in one request. A page each at worst, so 64 are 256 KiB. */
#define MAX_SEGMENTS       64

/* The part of a request that is not the caller's. */
struct blk_control {
    struct blk_header header;
    volatile u8 status;
};

struct virtio_blk {
    struct block_device block;
    struct virtio_device vdev;
    struct virtqueue *vq;
    struct blk_control *control;        /* a page of its own */
    struct page *control_page;
    unsigned max_segments;
    bool dead;                          /* it stopped answering and was reset */
    spinlock_t lock;
    char name[8];
    struct virtq_buffer buffers[MAX_SEGMENTS + 2];
};

static unsigned disk_count;

/* Wait for the one request that is on its way. */
static int wait_done(struct virtio_blk *blk, u64 timeout_us)
{
    u64 start = rdtsc();
    u64 limit = wait_us_to_tsc(timeout_us);

    while (!virtqueue_take(blk->vq, NULL)) {
        if (rdtsc() - start > limit) {
            /* The device still owns the caller's memory. Only a reset ends that. */
            klog(KLOG_ERROR, "%s: no answer, giving up the disk", blk->name);
            virtio_reset(&blk->vdev);
            blk->dead = true;
            return -EIO;
        }
        pause_cpu();
    }
    switch (blk->control->status) {
    case STATUS_OK:          return 0;
    case STATUS_UNSUPPORTED: return -EOPNOTSUPP;
    default:                 return -EIO;
    }
}

/* Send a request with the `segments` pieces of data in buffers[1] and up. */
static int request(struct virtio_blk *blk, enum blk_request_type type, u64 sector,
                   unsigned segments)
{
    phys_addr_t control = page_to_phys(blk->control_page);
    int rc;

    blk->control->header = (struct blk_header){ .type = type, .sector = sector };
    blk->control->status = STATUS_PENDING;
    blk->buffers[0] = (struct virtq_buffer){
        .addr = control + offsetof(struct blk_control, header),
        .len = sizeof(struct blk_header),
    };
    blk->buffers[segments + 1] = (struct virtq_buffer){
        .addr = control + offsetof(struct blk_control, status),
        .len = 1,
        .from_device = true,
    };
    rc = virtqueue_add(blk->vq, blk->buffers, segments + 2, blk);
    if (rc < 0)
        return rc;
    virtqueue_notify(blk->vq);
    return wait_done(blk, type == REQUEST_FLUSH ? FLUSH_TIMEOUT_US : TIMEOUT_US);
}

/*
 * Describe as much of `buf` as fits in one request in buffers[1] and up. Returns the
 * number of bytes, which are whole sectors, or a negative errno.
 */
static long describe(struct virtio_blk *blk, const u8 *buf, size_t len,
                     bool from_device, unsigned *segments)
{
    struct virtq_buffer *last = &blk->buffers[0];
    size_t done = 0, excess;

    *segments = 0;
    while (done < len) {
        size_t offset = (uintptr_t)(buf + done) & (PAGE_SIZE - 1);
        size_t n = MIN(len - done, PAGE_SIZE - offset);
        phys_addr_t phys = kernel_ptr_to_phys(buf + done);

        if (!phys)
            return -EFAULT;
        if (*segments && last->addr + last->len == phys) {
            last->len += (u32)n;
        } else {
            if (*segments == blk->max_segments)
                break;
            last = &blk->buffers[++*segments];
            *last = (struct virtq_buffer){ phys, (u32)n, from_device };
        }
        done += n;
    }

    /* The last sector may continue in a piece that did not fit. */
    for (excess = done % BLOCK_SECTOR_SIZE; excess; last--) {
        size_t n = MIN(excess, (size_t)last->len);

        last->len -= (u32)n;
        excess -= n;
        done -= n;
        if (!last->len)
            --*segments;
    }
    return (long)done;
}

static int transfer(struct block_device *dev, enum blk_request_type type, u64 lba,
                    u32 count, const u8 *buf)
{
    struct virtio_blk *blk = dev->private;
    size_t left = (size_t)count * BLOCK_SECTOR_SIZE;
    int rc = 0;

    spinlock_acquire(&blk->lock);
    while (left && rc == 0) {
        unsigned segments;
        long n = describe(blk, buf, left, type == REQUEST_READ, &segments);

        rc = blk->dead ? -EIO : n < 0 ? (int)n : request(blk, type, lba, segments);
        if (rc == 0) {
            buf += n;
            left -= (size_t)n;
            lba += (u64)n / BLOCK_SECTOR_SIZE;
        }
    }
    spinlock_release(&blk->lock);
    return rc;
}

static int blk_read(struct block_device *dev, u64 lba, u32 count, void *buf)
{
    return transfer(dev, REQUEST_READ, lba, count, buf);
}

static int blk_write(struct block_device *dev, u64 lba, u32 count, const void *buf)
{
    return transfer(dev, REQUEST_WRITE, lba, count, buf);
}

static int blk_flush(struct block_device *dev)
{
    struct virtio_blk *blk = dev->private;
    int rc;

    spinlock_acquire(&blk->lock);
    rc = blk->dead ? -EIO : request(blk, REQUEST_FLUSH, 0, 0);
    spinlock_release(&blk->lock);
    return rc;
}

static int blk_setup(struct virtio_blk *blk, struct pci_device *pci)
{
    const volatile struct blk_config *config;
    int rc = virtio_open(&blk->vdev, pci, VIRTIO_BLK_F_SEG_MAX | VIRTIO_BLK_F_RO |
                                          VIRTIO_BLK_F_FLUSH);

    if (rc < 0)
        return rc;
    config = (const volatile void *)blk->vdev.config;
    if (!config || blk->vdev.config_size < sizeof(*config))
        return -ENODEV;
    blk->control_page = pmm_alloc_page(GFP_KERNEL);
    blk->vq = virtqueue_create(&blk->vdev, 0, MAX_SEGMENTS * 2);
    /* A sector can be in two pieces, and there are the header and the status. */
    if (!blk->control_page || !blk->vq || virtqueue_size(blk->vq) < 4)
        return -ENOMEM;
    blk->control = phys_to_virt(page_to_phys(blk->control_page));

    blk->max_segments = MIN((unsigned)MAX_SEGMENTS, virtqueue_size(blk->vq) - 2u);
    if (blk->vdev.features & VIRTIO_BLK_F_SEG_MAX)
        blk->max_segments = MAX(2u, MIN(blk->max_segments, config->seg_max));

    ksnprintf(blk->name, sizeof(blk->name), "vd%c", 'a' + disk_count);
    blk->block = (struct block_device){
        .name = blk->name,
        .sectors = config->capacity[0] | (u64)config->capacity[1] << 32,
        .read = blk_read,
        .write = blk->vdev.features & VIRTIO_BLK_F_RO ? NULL : blk_write,
        .flush = blk->vdev.features & VIRTIO_BLK_F_FLUSH ? blk_flush : NULL,
        .private = blk,
    };
    virtio_start(&blk->vdev);
    return block_register(&blk->block);
}

static int blk_probe(struct pci_device *pci)
{
    struct virtio_blk *blk = kmalloc_zeroed(sizeof(*blk));
    int rc;

    if (!blk)
        return -ENOMEM;
    rc = blk_setup(blk, pci);
    if (rc < 0) {
        virtio_close(&blk->vdev);
        virtqueue_destroy(blk->vq);
        if (blk->control_page)
            pmm_free_pages(blk->control_page, 0);
        kfree(blk, sizeof(*blk));
        return rc;
    }
    disk_count++;
    pci->driver_data = blk;
    return 0;
}

static const struct pci_id blk_ids[] = {
    { .vendor = VIRTIO_PCI_VENDOR, .device = 0x1001 },   /* with the old interface */
    { .vendor = VIRTIO_PCI_VENDOR, .device = 0x1042 },
    { 0 },
};

static const struct pci_driver blk_driver = {
    .name = "virtio-blk",
    .ids = blk_ids,
    .probe = blk_probe,
};

static int virtio_blk_init(void)
{
    pci_register_driver(&blk_driver);
    return 0;
}

module_init(virtio_blk_init);
