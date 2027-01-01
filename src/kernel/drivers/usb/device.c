/*
 * device.c - getting to know a device. See usb.h.
 */
#include "core.h"
#include <byteorder.h>
#include <export.h>
#include <klog.h>
#include <kprintf.h>
#include <spinlock.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <wait.h>

KLOG_SUBSYSTEM("usb");

/* ------------------------------------------------------------ descriptors -- */

struct device_descriptor {
    u8 length, type;
    u16 usb_version;
    u8 class_code, subclass, protocol;
    u8 control_size;            /* a power of 2 from USB 3 on */
    u16 vendor, product, version;
    u8 strings[3];
    u8 configurations;
} __attribute__((packed));

struct configuration_descriptor {
    u8 length, type;
    u16 total_length;
    u8 interfaces, value, name, attributes, power;
} __attribute__((packed));

struct interface_descriptor {
    u8 length, type;
    u8 number, alternate, endpoints;
    u8 class_code, subclass, protocol, name;
} __attribute__((packed));

struct endpoint_descriptor {
    u8 length, type;
    u8 address, attributes;
    u16 packet_size;
    u8 interval;
} __attribute__((packed));

#define MAX_CONFIGURATION PAGE_SIZE

static int get_descriptor(struct usb_device *dev, enum usb_descriptor type, void *data,
                          u16 length)
{
    int n = usb_control(dev, USB_FROM_DEVICE | USB_STANDARD | USB_ON_DEVICE,
                        USB_GET_DESCRIPTOR, (u16)(type << 8), 0, data, length);

    return n < 0 ? n : n < length || ((u8 *)data)[1] != type ? -EIO : 0;
}

static void add_endpoint(struct usb_interface *interface, const struct endpoint_descriptor *d)
{
    if (interface->endpoint_count == USB_MAX_ENDPOINTS)
        return;
    interface->endpoints[interface->endpoint_count++] = (struct usb_endpoint){
        .address = d->address,
        .interval = d->interval,
        .type = d->attributes & 3,
        .packet_size = le16(d->packet_size) & 0x7FF,
        /* High speed has it here, and super speed in a descriptor of its own. */
        .burst = interface->device->speed == USB_SPEED_HIGH ? le16(d->packet_size) >> 11 & 3 : 0,
    };
}

/* Go through all descriptors of the configuration. Only the first form of each interface
 * ("alternate setting") is used. */
static void parse_configuration(struct usb_device *dev)
{
    struct usb_interface *interface = NULL;
    const u8 *at = dev->configuration, *end = at + dev->configuration_size;

    for (; at + 2 <= end && at[0] >= 2 && at + at[0] <= end; at += at[0]) {
        const struct interface_descriptor *d = (const void *)at;

        if (at[1] == USB_DESC_INTERFACE && at[0] >= sizeof(*d)) {
            interface = NULL;
            if (d->alternate || dev->interface_count == USB_MAX_INTERFACES)
                continue;
            interface = &dev->interfaces[dev->interface_count++];
            *interface = (struct usb_interface){
                .device = dev,
                .number = d->number,
                .class_code = (u32)d->class_code << 16 | (u32)d->subclass << 8 | d->protocol,
                .descriptors = at + at[0],
            };
            continue;
        }
        if (!interface)
            continue;
        interface->descriptors_size = (size_t)(at + at[0] - interface->descriptors);
        if (at[1] == USB_DESC_ENDPOINT && at[0] >= sizeof(struct endpoint_descriptor))
            add_endpoint(interface, (const void *)at);
        else if (at[1] == USB_DESC_COMPANION && at[0] >= 6 && interface->endpoint_count)
            interface->endpoints[interface->endpoint_count - 1].burst = at[2];
    }
}

static int read_configuration(struct usb_device *dev)
{
    struct configuration_descriptor head;
    int rc = get_descriptor(dev, USB_DESC_CONFIGURATION, &head, sizeof(head));

    if (rc < 0)
        return rc;
    dev->configuration_size = MIN((size_t)le16(head.total_length), (size_t)MAX_CONFIGURATION);
    if (dev->configuration_size < sizeof(head))
        return -EIO;
    dev->configuration = kmalloc(dev->configuration_size);
    if (!dev->configuration)
        return -ENOMEM;
    rc = get_descriptor(dev, USB_DESC_CONFIGURATION, dev->configuration,
                        (u16)dev->configuration_size);
    if (rc < 0)
        return rc;
    parse_configuration(dev);
    return usb_control(dev, USB_TO_DEVICE | USB_STANDARD | USB_ON_DEVICE,
                       USB_SET_CONFIGURATION, head.value, 0, NULL, 0);
}

static int read_device(struct usb_device *dev)
{
    struct device_descriptor d;
    unsigned size;
    /* The size of its packets is in the first 8 bytes, which fit into the smallest. */
    int rc = get_descriptor(dev, USB_DESC_DEVICE, &d, 8);

    if (rc < 0)
        return rc;
    size = dev->speed >= USB_SPEED_SUPER ? 1u << (d.control_size & 0xF) : d.control_size;
    if (size < 8 || size > 512)
        return -EIO;
    rc = dev->host->ops->set_control_size(dev, size);
    if (rc == 0)
        rc = get_descriptor(dev, USB_DESC_DEVICE, &d, sizeof(d));
    if (rc < 0)
        return rc;
    dev->vendor = le16(d.vendor);
    dev->product = le16(d.product);
    dev->device_class = d.class_code;
    return 0;
}

/* ----------------------------------------------------------------- devices -- */

static struct list_head hosts = LIST_HEAD_INIT(hosts);
static spinlock_t tree_lock = SPINLOCK_INIT;

u64 usb_tree_lock(void)
{
    return spinlock_irqsave(&tree_lock);
}

void usb_tree_unlock(u64 flags)
{
    spinlock_unlock_irqrestore(&tree_lock, flags);
}

void usb_hosts_add(struct usb_host *host)
{
    u64 flags = usb_tree_lock();

    list_add_tail(&host->list, &hosts);
    usb_tree_unlock(flags);
}

void usb_hosts_remove(struct usb_host *host)
{
    u64 flags = usb_tree_lock();

    list_del(&host->list);
    usb_tree_unlock(flags);
}

static void for_each_below(struct usb_hub *hub,
                           void (*fn)(struct usb_interface *interface, void *arg), void *arg)
{
    for (unsigned port = 1; port <= hub->ports; port++) {
        struct usb_device *dev = hub->children[port];

        if (!dev)
            continue;
        for (unsigned i = 0; i < dev->interface_count; i++)
            fn(&dev->interfaces[i], arg);
        if (dev->hub)
            for_each_below(dev->hub, fn, arg);
    }
}

void usb_for_each_interface(void (*fn)(struct usb_interface *interface, void *arg), void *arg)
{
    struct usb_host *host;

    list_for_each_entry(host, &hosts, list)
        for_each_below(&host->hub, fn, arg);
}

/* In Mbit/s. There are faster ones, which are not told apart here. */
static const char *speed_name(enum usb_speed speed)
{
    static const char *const names[] = {
        [USB_SPEED_FULL] = "12", [USB_SPEED_LOW] = "1.5", [USB_SPEED_HIGH] = "480",
        [USB_SPEED_SUPER] = "5000", [USB_SPEED_SUPER_PLUS] = "10000",
    };

    return speed && speed < ARRAY_SIZE(names) ? names[speed] : "20000";
}

/* A line for each interface: the device, its ids and speed, the class and the driver. */
static void show_interface(struct usb_interface *i, void *out)
{
    const struct usb_device *dev = i->device;

    text_printf(out, "%s %04x:%04x %s %u %06x %s\n", dev->name, dev->vendor, dev->product,
                speed_name(dev->speed), i->number, i->class_code,
                i->driver ? i->driver->name : "-");
}

void usb_show(struct textbuf *out)
{
    u64 flags = usb_tree_lock();

    usb_for_each_interface(show_interface, out);
    usb_tree_unlock(flags);
}

struct usb_device *usb_device_create(struct usb_hub *hub, unsigned port, enum usb_speed speed)
{
    struct usb_device *dev = kmalloc_zeroed(sizeof(*dev));
    int rc;

    if (!dev)
        return NULL;
    dev->host = hub->host;
    dev->parent = hub;
    dev->port = port;
    dev->speed = speed;
    if (hub->device)
        ksnprintf(dev->name, sizeof(dev->name), "%s.%u", hub->device->name, port);
    else
        ksnprintf(dev->name, sizeof(dev->name), "%u-%u", hub->host->number, port);
    rc = dev->host->ops->add_device(dev);
    if (rc < 0) {
        klog(KLOG_WARN, "%s: does not take an address: %d", dev->name, rc);
        kfree(dev, sizeof(*dev));
        return NULL;
    }
    rc = read_device(dev);
    if (rc == 0)
        rc = read_configuration(dev);
    if (rc < 0) {
        klog(KLOG_WARN, "%s: does not say what it is: %d", dev->name, rc);
        usb_device_destroy(dev);
        return NULL;
    }
    klog(KLOG_INFO, "%s: %04x:%04x, %s Mbit/s", dev->name, dev->vendor, dev->product,
         speed_name(speed));
    return dev;
}

void usb_device_destroy(struct usb_device *dev)
{
    usb_drivers_leave(dev);
    dev->host->ops->remove_device(dev);
    if (dev->configuration)
        kfree(dev->configuration, dev->configuration_size);
    kfree(dev, sizeof(*dev));
}

/* --------------------------------------------------------------- transfers -- */

int usb_control(struct usb_device *dev, u8 type, u8 request, u16 value, u16 index, void *data,
                u16 length)
{
    return dev->gone ? -ENODEV
                     : dev->host->ops->control(dev, type, request, value, index, data, length);
}
EXPORT_SYMBOL(usb_control);

int usb_open(struct usb_device *dev, const struct usb_endpoint *endpoint)
{
    return dev->gone ? -ENODEV : dev->host->ops->open(dev, endpoint);
}
EXPORT_SYMBOL(usb_open);

int usb_submit(struct usb_transfer *transfer)
{
    struct usb_device *dev = transfer->device;

    return dev->gone ? -ENODEV : dev->host->ops->submit(transfer);
}
EXPORT_SYMBOL(usb_submit);

void usb_poll(struct usb_device *dev)
{
    dev->host->ops->poll(dev->host);
}
EXPORT_SYMBOL(usb_poll);

int usb_clear_halt(struct usb_device *dev, const struct usb_endpoint *endpoint)
{
    int rc;

    if (dev->gone)
        return -ENODEV;
    rc = dev->host->ops->clear_halt(dev, endpoint);
    if (rc < 0)
        return rc;
    return usb_control(dev, USB_TO_DEVICE | USB_STANDARD | USB_ON_ENDPOINT, USB_CLEAR_FEATURE,
                       0, endpoint->address, NULL, 0);
}
EXPORT_SYMBOL(usb_clear_halt);

void usb_close(struct usb_device *dev, const struct usb_endpoint *endpoint)
{
    dev->host->ops->close(dev, endpoint);
}
EXPORT_SYMBOL(usb_close);
