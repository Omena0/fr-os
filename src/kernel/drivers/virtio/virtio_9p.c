/*
 * virtio_9p.c - 9P servers in the hypervisor, such as QEMU's -virtfs.
 *
 * A request is one buffer that the device reads and one that it writes. The end is
 * polled for, as in virtio_blk.c and for the same reason.
 */
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <p9_channel.h>
#include <pmm.h>
#include <virtio.h>
#include <vmm.h>
#include <wait.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("virtio-9p");

#define VIRTIO_9P_F_TAG (1ull << 0)

#define BUFFER_ORDER    6u                      /* 256 KiB for each direction */
#define BUFFER_BYTES    ((u32)PAGE_SIZE << BUFFER_ORDER)

/* The host may have to wait for a disk of its own, which can be a slow one. */
#define TIMEOUT_US      (120 * 1000000ull)

struct virtio_9p {
    struct p9_channel channel;
    struct virtio_device vdev;
    struct virtqueue *vq;
    struct page *request, *reply;
    bool dead;                  /* it stopped answering and was reset */
};

static struct list_head channels = LIST_HEAD_INIT(channels);

void p9_channel_register(struct p9_channel *ch)
{
    list_add_tail(&ch->list, &channels);
    klog(KLOG_INFO, "the host shares \"%s\"", ch->tag);
}

struct p9_channel *p9_channel_find(const char *tag)
{
    struct p9_channel *ch;

    list_for_each_entry(ch, &channels, list)
        if (!strcmp(ch->tag, tag))
            return ch;
    return NULL;
}

struct p9_channel *p9_channel_next(struct p9_channel *ch)
{
    struct list_head *next = ch ? ch->list.next : channels.next;

    return next == &channels ? NULL : list_entry(next, struct p9_channel, list);
}

static int p9_exchange(struct p9_channel *ch, u32 length)
{
    struct virtio_9p *dev = ch->private;
    const struct virtq_buffer buffers[] = {
        { .addr = page_to_phys(dev->request), .len = length },
        { .addr = page_to_phys(dev->reply), .len = ch->size, .from_device = true },
    };
    u64 start, limit = wait_us_to_tsc(TIMEOUT_US);
    u32 written = 0;
    int rc;

    if (dev->dead)
        return -EIO;
    rc = virtqueue_add(dev->vq, buffers, ARRAY_SIZE(buffers), dev);
    if (rc < 0)
        return rc;
    virtqueue_notify(dev->vq);
    start = rdtsc();
    while (!virtqueue_take(dev->vq, &written)) {
        if (rdtsc() - start > limit) {
            klog(KLOG_ERROR, "%s: no answer, giving it up", ch->tag);
            virtio_reset(&dev->vdev);
            dev->dead = true;
            return -EIO;
        }
        pause_cpu();
    }
    return (int)MIN(written, ch->size);
}

static int p9_setup(struct virtio_9p *dev, struct pci_device *pci)
{
    struct p9_channel *ch = &dev->channel;
    u16 length;
    int rc = virtio_open(&dev->vdev, pci, VIRTIO_9P_F_TAG);

    if (rc < 0)
        return rc;
    if (!(dev->vdev.features & VIRTIO_9P_F_TAG) || !dev->vdev.config ||
        dev->vdev.config_size < sizeof(length))
        return -ENODEV;
    length = *(const volatile u16 *)dev->vdev.config;
    if (!length || length > P9_TAG_MAX || dev->vdev.config_size < sizeof(length) + length)
        return -EINVAL;
    for (u16 i = 0; i < length; i++)
        ch->tag[i] = (char)dev->vdev.config[sizeof(length) + i];

    dev->request = pmm_alloc_pages(BUFFER_ORDER, GFP_KERNEL);
    dev->reply = pmm_alloc_pages(BUFFER_ORDER, GFP_KERNEL);
    dev->vq = virtqueue_create(&dev->vdev, 0, 2);
    if (!dev->request || !dev->reply || !dev->vq)
        return -ENOMEM;
    ch->size = BUFFER_BYTES;
    ch->request = phys_to_virt(page_to_phys(dev->request));
    ch->reply = phys_to_virt(page_to_phys(dev->reply));
    ch->exchange = p9_exchange;
    ch->private = dev;
    virtio_start(&dev->vdev);
    return 0;
}

static int p9_probe(struct pci_device *pci)
{
    struct virtio_9p *dev = kmalloc_zeroed(sizeof(*dev));
    int rc;

    if (!dev)
        return -ENOMEM;
    rc = p9_setup(dev, pci);
    if (rc < 0) {
        virtio_close(&dev->vdev);
        virtqueue_destroy(dev->vq);
        if (dev->request)
            pmm_free_pages(dev->request, BUFFER_ORDER);
        if (dev->reply)
            pmm_free_pages(dev->reply, BUFFER_ORDER);
        kfree(dev, sizeof(*dev));
        return rc;
    }
    pci->driver_data = dev;
    p9_channel_register(&dev->channel);
    return 0;
}

static const struct pci_id p9_ids[] = {
    { .vendor = VIRTIO_PCI_VENDOR, .device = 0x1009 },   /* with the old interface */
    { .vendor = VIRTIO_PCI_VENDOR, .device = 0x1049 },
    { 0 },
};

static const struct pci_driver p9_driver = {
    .name = "virtio-9p",
    .ids = p9_ids,
    .probe = p9_probe,
};

static int virtio_9p_init(void)
{
    pci_register_driver(&p9_driver);
    return 0;
}

module_init(virtio_9p_init);
