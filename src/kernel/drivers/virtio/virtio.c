/*
 * virtio.c - setting up a virtio device over PCI, and split virtqueues.
 *
 * Capabilities in the configuration space say where the registers are. Devices that
 * also have the older interface work, as long as they have these.
 */
#include <export.h>
#include <virtio.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <pmm.h>
#include <vmm.h>
#include <wait.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("virtio");

/* A capability: where to find one kind of registers. */
#define CAP_TYPE        3
#define CAP_BAR         4
#define CAP_OFFSET      8
#define CAP_LENGTH      12
#define CAP_NOTIFY_MULT 16

#define CAP_COMMON      1
#define CAP_NOTIFY      2
#define CAP_INTERRUPT   3
#define CAP_DEVICE      4

struct virtio_common_config {
    u32 device_feature_select;
    u32 device_feature;
    u32 driver_feature_select;
    u32 driver_feature;
    u16 msix_config;
    u16 num_queues;
    u8 device_status;
    u8 config_generation;
    u16 queue_select;
    u16 queue_size;
    u16 queue_msix_vector;
    u16 queue_enable;
    u16 queue_notify_off;
    u32 queue_desc[2];          /* low and high half of a physical address */
    u32 queue_driver[2];
    u32 queue_device[2];
};
_Static_assert(sizeof(struct virtio_common_config) == 56, "virtio 1.x, 4.1.4.3");

#define STATUS_ACKNOWLEDGE 0x01
#define STATUS_DRIVER      0x02
#define STATUS_DRIVER_OK   0x04
#define STATUS_FEATURES_OK 0x08
#define STATUS_FAILED      0x80

#define NO_VECTOR          0xFFFF
#define RESET_TIMEOUT_US   1000000

/* ------------------------------------------------- the device --------------- */

/* Map the registers of one kind. Returns NULL if the device does not have them. */
static volatile void *map_registers(struct pci_device *pci, u8 type, size_t *size,
                                    unsigned *cap)
{
    unsigned at = 0;

    while ((at = pci_find_capability(pci, PCI_CAP_VENDOR, at)) != 0) {
        volatile void *regs;

        if (pci_read8(pci, at + CAP_TYPE) != type)
            continue;
        *size = pci_read32(pci, at + CAP_LENGTH);
        regs = pci_map_bar(pci, pci_read8(pci, at + CAP_BAR),
                           pci_read32(pci, at + CAP_OFFSET), *size);
        if (!regs)
            continue;           /* there may be another one in a BAR of memory */
        if (cap)
            *cap = at;
        return regs;
    }
    *size = 0;
    return NULL;
}

static void add_status(struct virtio_device *vdev, u8 bits)
{
    vdev->common->device_status |= bits;
}

void virtio_reset(struct virtio_device *vdev)
{
    u64 start = rdtsc();
    u64 limit = wait_us_to_tsc(RESET_TIMEOUT_US);

    vdev->common->device_status = 0;
    while (vdev->common->device_status != 0) {
        if (rdtsc() - start > limit) {
            klog(KLOG_ERROR, "a device does not reset");
            return;
        }
        pause_cpu();
    }
}
EXPORT_SYMBOL(virtio_reset);

static u64 device_features(struct virtio_device *vdev)
{
    u64 features;

    vdev->common->device_feature_select = 0;
    features = vdev->common->device_feature;
    vdev->common->device_feature_select = 1;
    return features | (u64)vdev->common->device_feature << 32;
}

int virtio_open(struct virtio_device *vdev, struct pci_device *pci, u64 wanted)
{
    unsigned notify_cap;

    memset(vdev, 0, sizeof(*vdev));
    vdev->pci = pci;
    pci_enable(pci);
    vdev->common = map_registers(pci, CAP_COMMON, &vdev->common_size, NULL);
    vdev->notify = map_registers(pci, CAP_NOTIFY, &vdev->notify_size, &notify_cap);
    vdev->interrupt = map_registers(pci, CAP_INTERRUPT, &vdev->interrupt_size, NULL);
    vdev->config = map_registers(pci, CAP_DEVICE, &vdev->config_size, NULL);
    if (!vdev->common || vdev->common_size < sizeof(*vdev->common) || !vdev->notify)
        return -ENODEV;
    vdev->notify_multiplier = pci_read32(pci, notify_cap + CAP_NOTIFY_MULT);

    virtio_reset(vdev);
    add_status(vdev, STATUS_ACKNOWLEDGE);
    add_status(vdev, STATUS_DRIVER);

    vdev->features = device_features(vdev) & (wanted | VIRTIO_F_VERSION_1);
    vdev->common->driver_feature_select = 0;
    vdev->common->driver_feature = (u32)vdev->features;
    vdev->common->driver_feature_select = 1;
    vdev->common->driver_feature = (u32)(vdev->features >> 32);
    add_status(vdev, STATUS_FEATURES_OK);
    if (!(vdev->features & VIRTIO_F_VERSION_1) ||
        !(vdev->common->device_status & STATUS_FEATURES_OK))
        return -EOPNOTSUPP;
    return 0;
}
EXPORT_SYMBOL(virtio_open);

void virtio_start(struct virtio_device *vdev)
{
    add_status(vdev, STATUS_DRIVER_OK);
}
EXPORT_SYMBOL(virtio_start);

void virtio_close(struct virtio_device *vdev)
{
    if (vdev->common) {
        virtio_reset(vdev);
        add_status(vdev, STATUS_FAILED);
        mmio_unmap(vdev->common, vdev->common_size);
    }
    mmio_unmap(vdev->notify, vdev->notify_size);
    mmio_unmap(vdev->interrupt, vdev->interrupt_size);
    mmio_unmap(vdev->config, vdev->config_size);
    vdev->common = NULL;
    vdev->notify = NULL;
    vdev->interrupt = NULL;
    vdev->config = NULL;
}
EXPORT_SYMBOL(virtio_close);

/* ------------------------------------------------- interrupts --------------- */

int virtio_irq_request(struct virtio_device *vdev, irq_fn fn, void *arg, const char *name)
{
    int rc = pci_irq_request(vdev->pci, fn, arg, name);

    if (rc < 0)
        return rc;
    if (vdev->pci->irq_kind != PCI_IRQ_MSIX && !vdev->interrupt) {
        pci_irq_free(vdev->pci, arg);
        return -ENODEV;
    }
    /* pci.h has one vector for everything. */
    if (vdev->pci->irq_kind == PCI_IRQ_MSIX)
        vdev->common->msix_config = 0;
    return 0;
}
EXPORT_SYMBOL(virtio_irq_request);

void virtio_irq_free(struct virtio_device *vdev, void *arg)
{
    if (vdev->pci->irq_kind != PCI_IRQ_NONE)
        pci_irq_free(vdev->pci, arg);
}
EXPORT_SYMBOL(virtio_irq_free);

bool virtio_interrupted(struct virtio_device *vdev)
{
    /* Reading it also ends the interrupt of a line. */
    return vdev->pci->irq_kind == PCI_IRQ_MSIX || *vdev->interrupt;
}
EXPORT_SYMBOL(virtio_interrupted);

/* ------------------------------------------------- queues ------------------- */

struct virtq_desc {
    u64 addr;
    u32 len;
    u16 flags;
    u16 next;
};
#define DESC_F_NEXT  1          /* the request goes on at `next` */
#define DESC_F_WRITE 2          /* the device writes this buffer */

/* Requests for the device. */
struct virtq_avail {
    u16 flags;
    u16 idx;
    u16 ring[];
};
#define AVAIL_F_NO_INTERRUPT 1

/* Requests that it has finished. */
struct virtq_used {
    u16 flags;
    u16 idx;
    struct {
        u32 id;
        u32 len;
    } ring[];
};

/* Each of the three parts gets a page, which limits the size. */
#define QUEUE_MAX_SIZE   256
#define QUEUE_PAGE_ORDER 2
_Static_assert(QUEUE_MAX_SIZE * sizeof(struct virtq_desc) <= PAGE_SIZE,
               "the descriptors have to fit in a page");

/* Descriptors that are not in use form a list through their `next`. */
struct virtqueue {
    u16 index;
    u16 size;
    u16 free_head;
    u16 free_count;
    u16 used_seen;              /* how far we have read the used ring */
    struct virtq_desc *desc;
    volatile struct virtq_avail *avail;
    volatile struct virtq_used *used;
    volatile u16 *doorbell;
    struct page *pages;
    void *tokens[];             /* by the first descriptor of each request */
};

static void write_address(volatile u32 reg[2], phys_addr_t addr)
{
    reg[0] = (u32)addr;
    reg[1] = (u32)(addr >> 32);
}

struct virtqueue *virtqueue_create(struct virtio_device *vdev, u16 index,
                                   u16 max_size)
{
    volatile struct virtio_common_config *common = vdev->common;
    struct virtqueue *vq;
    phys_addr_t phys;
    size_t doorbell;
    u16 size;
    u8 *mem;

    common->queue_select = index;
    size = MIN(common->queue_size, MIN(max_size, (u16)QUEUE_MAX_SIZE));
    while (size & (size - 1))
        size &= size - 1;       /* down to a power of two */
    doorbell = (size_t)common->queue_notify_off * vdev->notify_multiplier;
    if (!size || doorbell + sizeof(u16) > vdev->notify_size)
        return NULL;

    vq = kmalloc_zeroed(sizeof(*vq) + size * sizeof(void *));
    if (!vq)
        return NULL;
    vq->pages = pmm_alloc_pages(QUEUE_PAGE_ORDER, GFP_KERNEL);
    if (!vq->pages) {
        kfree(vq, sizeof(*vq) + size * sizeof(void *));
        return NULL;
    }
    phys = page_to_phys(vq->pages);
    mem = phys_to_virt(phys);
    memset(mem, 0, PAGE_SIZE << QUEUE_PAGE_ORDER);

    vq->index = index;
    vq->size = size;
    vq->free_count = size;
    vq->desc = (struct virtq_desc *)mem;
    vq->avail = (volatile struct virtq_avail *)(mem + PAGE_SIZE);
    vq->used = (volatile struct virtq_used *)(mem + 2 * PAGE_SIZE);
    vq->doorbell = (volatile u16 *)(vdev->notify + doorbell);
    for (u16 i = 0; i < size; i++)
        vq->desc[i].next = i + 1;
    common->queue_msix_vector = NO_VECTOR;
    vq->avail->flags = AVAIL_F_NO_INTERRUPT;

    common->queue_size = size;
    write_address(common->queue_desc, phys);
    write_address(common->queue_driver, phys + PAGE_SIZE);
    write_address(common->queue_device, phys + 2 * PAGE_SIZE);
    common->queue_enable = 1;
    return vq;
}
EXPORT_SYMBOL(virtqueue_create);

void virtqueue_destroy(struct virtqueue *vq)
{
    if (!vq)
        return;
    pmm_free_pages(vq->pages, QUEUE_PAGE_ORDER);
    kfree(vq, sizeof(*vq) + vq->size * sizeof(void *));
}
EXPORT_SYMBOL(virtqueue_destroy);

u16 virtqueue_size(const struct virtqueue *vq)
{
    return vq->size;
}

void virtqueue_interrupt(struct virtio_device *vdev, struct virtqueue *vq)
{
    if (vdev->pci->irq_kind == PCI_IRQ_MSIX) {
        vdev->common->queue_select = vq->index;
        vdev->common->queue_msix_vector = 0;
    }
    vq->avail->flags = 0;
}
EXPORT_SYMBOL(virtqueue_interrupt);

int virtqueue_add(struct virtqueue *vq, const struct virtq_buffer *buffers,
                  unsigned count, void *token)
{
    u16 head = vq->free_head;
    u16 at = head;
    u16 last = head;

    if (!count)
        return -EINVAL;
    if (count > vq->free_count)
        return -ENOSPC;
    for (unsigned i = 0; i < count; i++) {
        struct virtq_desc *d = &vq->desc[at];

        d->addr = buffers[i].addr;
        d->len = buffers[i].len;
        d->flags = DESC_F_NEXT | (buffers[i].from_device ? DESC_F_WRITE : 0);
        last = at;
        at = d->next;
    }
    vq->desc[last].flags &= (u16)~DESC_F_NEXT;
    vq->free_head = at;
    vq->free_count -= (u16)count;
    vq->tokens[head] = token;

    /* The device may look at any time, so the index goes last. The CPU keeps the
     * order of writes; the barrier is for the compiler. */
    vq->avail->ring[vq->avail->idx & (vq->size - 1)] = head;
    cpu_barrier();
    vq->avail->idx++;
    return 0;
}
EXPORT_SYMBOL(virtqueue_add);

void virtqueue_notify(struct virtqueue *vq)
{
    cpu_serialize();
    *vq->doorbell = vq->index;
}
EXPORT_SYMBOL(virtqueue_notify);

void *virtqueue_take(struct virtqueue *vq, u32 *written)
{
    unsigned slot = vq->used_seen & (vq->size - 1);
    void *token;
    u16 head, last, count = 1;

    if (vq->used->idx == vq->used_seen)
        return NULL;
    cpu_barrier();
    head = (u16)vq->used->ring[slot].id;
    if (written)
        *written = vq->used->ring[slot].len;
    vq->used_seen++;
    if (head >= vq->size || !vq->tokens[head]) {
        klog(KLOG_ERROR, "a device finished request %u, which does not exist", head);
        return NULL;
    }

    for (last = head; vq->desc[last].flags & DESC_F_NEXT; last = vq->desc[last].next)
        count++;
    vq->desc[last].next = vq->free_head;
    vq->free_head = head;
    vq->free_count += count;
    token = vq->tokens[head];
    vq->tokens[head] = NULL;
    return token;
}
EXPORT_SYMBOL(virtqueue_take);
