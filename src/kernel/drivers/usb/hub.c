/*
 * hub.c - ports: those of a controller, and the devices that have more of them. See usb.h.
 */
#include "core.h"
#include <byteorder.h>
#include <export.h>
#include <klog.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <wait.h>

KLOG_SUBSYSTEM("usb");

/* By the standard. A plug makes contact several times while it is pushed in. */
#define DEBOUNCE_US         100000
#define RECOVERY_US         10000       /* after a reset */
#define ATTEMPTS            3

/* ------------------------------------------------------------------- ports -- */

static void set_child(struct usb_hub *hub, unsigned port, struct usb_device *dev)
{
    u64 flags = usb_tree_lock();

    hub->children[port] = dev;
    usb_tree_unlock(flags);
}

static void set_hub(struct usb_device *dev, struct usb_hub *hub)
{
    u64 flags = usb_tree_lock();

    dev->hub = hub;
    usb_tree_unlock(flags);
}

static void port_disconnect(struct usb_hub *hub, unsigned port)
{
    struct usb_device *dev = hub->children[port];

    if (!dev)
        return;
    set_child(hub, port, NULL);
    klog(KLOG_INFO, "%s: disconnected", dev->name);
    usb_device_destroy(dev);
}

/* All that is behind a port does not answer any more. */
static void mark_gone(struct usb_device *dev)
{
    dev->gone = true;
    for (unsigned port = 1; dev->hub && port <= dev->hub->ports; port++)
        if (dev->hub->children[port])
            mark_gone(dev->hub->children[port]);
}

static void port_connect(struct usb_hub *hub, unsigned port)
{
    struct usb_port_status status;

    for (unsigned i = 0; i < ATTEMPTS; i++) {
        struct usb_device *dev;

        wait_sleep_us(DEBOUNCE_US);
        if (hub->ops->port_status(hub, port, &status) < 0 || !status.connected)
            return;
        if (hub->ops->port_reset(hub, port) < 0)
            continue;
        wait_sleep_us(RECOVERY_US);
        if (hub->ops->port_status(hub, port, &status) < 0 || !status.enabled)
            continue;
        dev = usb_device_create(hub, port, status.speed);
        if (dev) {
            set_child(hub, port, dev);
            usb_drivers_find(dev);
            return;
        }
    }
    klog(KLOG_WARN, "port %u: the device does not work", port);
}

static void look_at_port(struct usb_hub *hub, unsigned port)
{
    struct usb_device *dev = hub->children[port];
    struct usb_port_status status;

    if (hub->ops->port_status(hub, port, &status) < 0)
        return;
    /* It can also have been replaced between two looks. */
    if (dev && (!status.connected || status.connection_changed || !status.enabled)) {
        mark_gone(dev);
        port_disconnect(hub, port);
    }
    if (status.connected && !hub->children[port])
        port_connect(hub, port);
}

static void look_at_hub(struct work *work)
{
    struct usb_hub *hub = list_entry(work, struct usb_hub, work);

    for (unsigned port = 1; port <= hub->ports; port++) {
        u32 bit = 1u << (port % 32);

        if (__atomic_fetch_and(&hub->changed[port / 32], ~bit, __ATOMIC_SEQ_CST) & bit)
            look_at_port(hub, port);
    }
}

void usb_port_changed(struct usb_hub *hub, unsigned port)
{
    if (port > __atomic_load_n(&hub->ports, __ATOMIC_ACQUIRE))
        return;
    __atomic_fetch_or(&hub->changed[port / 32], 1u << (port % 32), __ATOMIC_SEQ_CST);
    usb_queue_work(&hub->work);
}
EXPORT_SYMBOL(usb_port_changed);

int usb_hub_init(struct usb_hub *hub, unsigned ports)
{
    work_init(&hub->work, look_at_hub);
    hub->children = kmalloc_zeroed((ports + 1) * sizeof(*hub->children));
    if (!hub->children)
        return -ENOMEM;
    __atomic_store_n(&hub->ports, ports, __ATOMIC_RELEASE);
    return 0;
}

void usb_hub_destroy(struct usb_hub *hub)
{
    if (!hub->children)
        return;
    usb_cancel_work(&hub->work);
    for (unsigned port = 1; port <= hub->ports; port++)
        port_disconnect(hub, port);
    kfree(hub->children, (hub->ports + 1) * sizeof(*hub->children));
}

/* ----------------------------------------------------------- hubs as devices -- */

enum hub_feature {
    PORT_RESET = 4, PORT_POWER = 8,
    CHANGED_CONNECTION = 16, CHANGED_ENABLE, CHANGED_SUSPEND, CHANGED_CURRENT, CHANGED_RESET,
    CHANGED_LINK = 25, CHANGED_CONFIG, CHANGED_WARM_RESET = 29,
};

#define STATUS_CONNECTED    (1u << 0)
#define STATUS_ENABLED      (1u << 1)
#define STATUS_RESETTING    (1u << 4)
#define STATUS_LOW_SPEED    (1u << 9)   /* not in USB 3 */
#define STATUS_HIGH_SPEED   (1u << 10)

#define RESET_TIMEOUT_US    500000
#define RESET_POLL_US       10000

struct hub_descriptor {
    u8 length, type, ports;
    u16 attributes;
    u8 power_time;              /* in units of 2 ms */
    u8 current;
    u8 rest[9];
} __attribute__((packed));

struct hub_device {
    struct usb_hub hub;
    struct usb_transfer transfer;
    const struct usb_endpoint *endpoint;
    struct work repair;
    u8 *changes;                /* what it reports: a bit for each port, from 1 */
};

static bool is_super(const struct usb_hub *hub)
{
    return hub->device->speed >= USB_SPEED_SUPER;
}

static int port_feature(struct usb_hub *hub, unsigned port, enum usb_request request,
                        enum hub_feature feature)
{
    return usb_control(hub->device, USB_TO_DEVICE | USB_CLASS | USB_ON_OTHER, request,
                       (u16)feature, (u16)port, NULL, 0);
}

static int hub_port_status(struct usb_hub *hub, unsigned port, struct usb_port_status *status)
{
    static const u8 usual[] = {
        CHANGED_CONNECTION, CHANGED_ENABLE, CHANGED_SUSPEND, CHANGED_CURRENT, CHANGED_RESET,
    };
    static const u8 super[] = {
        CHANGED_CONNECTION, 0, 0, CHANGED_CURRENT, CHANGED_RESET, CHANGED_WARM_RESET,
        CHANGED_LINK, CHANGED_CONFIG,
    };
    const u8 *features = is_super(hub) ? super : usual;
    size_t count = is_super(hub) ? ARRAY_SIZE(super) : ARRAY_SIZE(usual);
    u16 data[2];
    int rc = usb_control(hub->device, USB_FROM_DEVICE | USB_CLASS | USB_ON_OTHER,
                         USB_GET_STATUS, 0, (u16)port, data, sizeof(data));

    if (rc < (int)sizeof(data))
        return rc < 0 ? rc : -EIO;
    for (unsigned i = 0; i < count; i++)
        if (le16(data[1]) & 1u << i && features[i])
            port_feature(hub, port, USB_CLEAR_FEATURE, features[i]);
    *status = (struct usb_port_status){
        .connected = le16(data[0]) & STATUS_CONNECTED,
        .enabled = le16(data[0]) & STATUS_ENABLED,
        .resetting = le16(data[0]) & STATUS_RESETTING,
        .connection_changed = le16(data[1]) & 1,
        .speed = is_super(hub) ? hub->device->speed
                 : le16(data[0]) & STATUS_LOW_SPEED ? USB_SPEED_LOW
                 : le16(data[0]) & STATUS_HIGH_SPEED ? USB_SPEED_HIGH : USB_SPEED_FULL,
    };
    return 0;
}

static int hub_port_reset(struct usb_hub *hub, unsigned port)
{
    int rc = port_feature(hub, port, USB_SET_FEATURE, PORT_RESET);

    for (unsigned waited = 0; rc >= 0 && waited < RESET_TIMEOUT_US; waited += RESET_POLL_US) {
        struct usb_port_status status;

        wait_sleep_us(RESET_POLL_US);
        rc = hub_port_status(hub, port, &status);
        if (rc == 0 && !status.resetting && status.enabled)
            return 0;
        if (rc == 0 && !status.connected)
            return -ENODEV;
    }
    return rc < 0 ? rc : -EIO;
}

static const struct usb_hub_ops hub_ops = {
    .port_status = hub_port_status, .port_reset = hub_port_reset,
};

static void hub_reports(struct usb_transfer *transfer)
{
    struct hub_device *h = transfer->private;

    if (transfer->status < 0) {
        usb_queue_work(&h->repair);
        return;
    }
    for (unsigned port = 1; port <= h->hub.ports; port++)
        if (port / 8 < transfer->actual && h->changes[port / 8] >> (port % 8) & 1)
            usb_port_changed(&h->hub, port);
    usb_submit(transfer);
}

static void hub_repair(struct work *work)
{
    struct hub_device *h = list_entry(work, struct hub_device, repair);

    if (usb_clear_halt(h->hub.device, h->endpoint) >= 0)
        usb_submit(&h->transfer);
}

static void hub_free(struct hub_device *h)
{
    usb_hub_destroy(&h->hub);
    if (h->changes)
        kfree(h->changes, h->endpoint->packet_size);
    kfree(h, sizeof(*h));
}

static int hub_setup(struct hub_device *h)
{
    struct usb_hub *hub = &h->hub;
    struct usb_device *dev = hub->device;
    struct hub_descriptor d;
    int type = is_super(hub) ? USB_DESC_SUPER_HUB : USB_DESC_HUB, rc;

    rc = usb_control(dev, USB_FROM_DEVICE | USB_CLASS | USB_ON_DEVICE, USB_GET_DESCRIPTOR,
                     (u16)(type << 8), 0, &d, sizeof(d));
    if (rc < 7)
        return rc < 0 ? rc : -EIO;
    rc = usb_hub_init(hub, MIN(d.ports, USB_MAX_PORTS));
    if (rc < 0)
        return rc;
    rc = dev->host->ops->set_hub(dev, hub->ports, le16(d.attributes) >> 5 & 3);
    if (rc == 0 && is_super(hub))
        rc = usb_control(dev, USB_TO_DEVICE | USB_CLASS | USB_ON_DEVICE, USB_SET_HUB_DEPTH,
                         (u16)(hub->depth - 1), 0, NULL, 0);
    if (rc >= 0)
        rc = usb_open(dev, h->endpoint);
    if (rc < 0)
        return rc;
    for (unsigned port = 1; port <= hub->ports; port++)
        port_feature(hub, port, USB_SET_FEATURE, PORT_POWER);
    wait_sleep_us(d.power_time * 2000u + RECOVERY_US);
    return 0;
}

static int hub_probe(struct usb_interface *interface)
{
    const struct usb_endpoint *endpoint = &interface->endpoints[0];
    struct usb_device *dev = interface->device;
    struct hub_device *h;
    int rc;

    if (!interface->endpoint_count || endpoint->type != USB_INTERRUPT ||
        !(endpoint->address & USB_FROM_DEVICE) || !endpoint->packet_size)
        return -ENODEV;
    if (dev->parent->depth == USB_MAX_DEPTH)
        return -EIO;
    h = kmalloc_zeroed(sizeof(*h));
    if (!h)
        return -ENOMEM;
    h->hub = (struct usb_hub){
        .host = dev->host, .device = dev, .ops = &hub_ops, .depth = dev->parent->depth + 1,
    };
    h->endpoint = endpoint;
    h->changes = kmalloc(endpoint->packet_size);
    h->transfer = (struct usb_transfer){
        .device = dev, .endpoint = endpoint, .data = h->changes,
        .length = endpoint->packet_size, .done = hub_reports, .private = h,
    };
    work_init(&h->repair, hub_repair);
    rc = h->changes ? hub_setup(h) : -ENOMEM;
    if (rc < 0) {
        hub_free(h);
        return rc;
    }
    interface->driver_data = h;
    set_hub(dev, &h->hub);
    klog(KLOG_INFO, "%s: a hub with %u ports", dev->name, h->hub.ports);
    for (unsigned port = 1; port <= h->hub.ports; port++)
        usb_port_changed(&h->hub, port);
    usb_submit(&h->transfer);
    return 0;
}

static void hub_remove(struct usb_interface *interface)
{
    struct hub_device *h = interface->driver_data;

    usb_close(interface->device, h->endpoint);
    usb_cancel_work(&h->repair);
    set_hub(interface->device, NULL);
    hub_free(h);
}

static const struct usb_id hub_ids[] = {
    { .vendor = USB_ANY, .product = USB_ANY, .class_code = USB_CLASS_HUB << 16,
      .class_mask = 0xFF0000 },
    { 0 },
};

struct usb_driver usb_hub_driver = {
    .name = "hub", .ids = hub_ids, .probe = hub_probe, .remove = hub_remove,
};
