/*
 * virtio.h - devices that a hypervisor provides, and the queues to talk to them.
 *
 * This follows version 1 of the specification, over PCI. A driver goes through
 * virtio_open(), virtqueue_create() for each queue and virtio_start(), and then puts
 * requests on a queue, tells the device, and takes back the ones it has finished.
 */
#ifndef VIRTIO_H
#define VIRTIO_H

#include <pci.h>
#include <types.h>

#define VIRTIO_PCI_VENDOR 0x1AF4

/* Feature bits that do not depend on the type of device. */
#define VIRTIO_F_VERSION_1 (1ull << 32)

struct virtio_common_config;

struct virtio_device {
    struct pci_device *pci;
    volatile struct virtio_common_config *common;
    size_t common_size;
    volatile u8 *config;        /* registers of this type of device, or NULL */
    size_t config_size;
    volatile u8 *notify;
    size_t notify_size;
    volatile u8 *interrupt;     /* why it interrupted, which a line needs */
    size_t interrupt_size;
    u32 notify_multiplier;
    u64 features;               /* what both sides have */
};

/* A piece of memory in a request. */
struct virtq_buffer {
    phys_addr_t addr;
    u32 len;
    bool from_device;           /* the device writes it */
};

struct virtqueue;

/*
 * Reset the device and agree on features: those in `wanted` that it has too. Returns
 * 0 or a negative errno. After any failure from here on, virtio_close() gives up the
 * device.
 */
int virtio_open(struct virtio_device *vdev, struct pci_device *pci, u64 wanted);
void virtio_start(struct virtio_device *vdev);

/*
 * Have `fn` called when the device has finished requests of the queues that
 * virtqueue_interrupt() is used for, and when its configuration changes. Before
 * virtio_start(). virtio_interrupted() says if it was this device, and has to be called once
 * in `fn`.
 */
int virtio_irq_request(struct virtio_device *vdev, irq_fn fn, void *arg, const char *name);
void virtio_irq_free(struct virtio_device *vdev, void *arg);
bool virtio_interrupted(struct virtio_device *vdev);

/* Stop the device. It does not touch memory any more when this returns. */
void virtio_reset(struct virtio_device *vdev);
void virtio_close(struct virtio_device *vdev);

/* Queue number `index` of the device, with room for `max_size` buffers or fewer. */
struct virtqueue *virtqueue_create(struct virtio_device *vdev, u16 index,
                                   u16 max_size);
/* Only for a device that has been reset. */
void virtqueue_destroy(struct virtqueue *vq);
u16 virtqueue_size(const struct virtqueue *vq);
/* Interrupt when a request is done. Without this a queue has to be polled. */
void virtqueue_interrupt(struct virtio_device *vdev, struct virtqueue *vq);

/*
 * The caller serializes the use of a queue.
 *
 * virtqueue_add() puts a request on it, whose buffers belong to the device until the
 * request is done. Those the device reads come first. `token` is not NULL and comes
 * back from virtqueue_take(), with the number of bytes the device has written.
 * Returns -ENOSPC if there is no room. virtqueue_notify() tells the device, once for
 * any number of requests. virtqueue_take() returns NULL if no request is done.
 */
int virtqueue_add(struct virtqueue *vq, const struct virtq_buffer *buffers,
                  unsigned count, void *token);
void virtqueue_notify(struct virtqueue *vq);
void *virtqueue_take(struct virtqueue *vq, u32 *written);

#endif
