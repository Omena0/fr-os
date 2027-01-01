/*
 * usb.h - devices on the Universal Serial Bus, their drivers, and the controllers that they
 * are connected to.
 *
 * A device has one or more interfaces, each of which is a thing of its own with a driver:
 * the keyboard and the mouse of one receiver, for example. Data goes through endpoints.
 *
 * Everything that has to wait for a device runs in one thread, that of usb_queue_work().
 * Also the functions of a driver are called there. Only usb_submit() and
 * usb_queue_work() are for other places, and interrupt handlers can call them. A driver of
 * disks is called with a spinlock, and can wait with usb_poll(): see there.
 * docs/src/drivers/usb.md describes the whole.
 */
#ifndef USB_H
#define USB_H

#include <list.h>
#include <types.h>
#include <worker.h>

struct usb_device;
struct usb_host;
struct usb_hub;
struct usb_interface;
struct usb_transfer;

/* ------------------------------------------------------- what is on the bus -- */

/* With the numbers that xHCI has for them. */
enum usb_speed {
    USB_SPEED_FULL = 1, USB_SPEED_LOW, USB_SPEED_HIGH, USB_SPEED_SUPER, USB_SPEED_SUPER_PLUS,
};

enum usb_descriptor {
    USB_DESC_DEVICE = 1, USB_DESC_CONFIGURATION, USB_DESC_STRING, USB_DESC_INTERFACE,
    USB_DESC_ENDPOINT,
    USB_DESC_HID = 0x21, USB_DESC_HID_REPORT,
    USB_DESC_HUB = 0x29, USB_DESC_SUPER_HUB, USB_DESC_COMPANION = 0x30,
};

/* The first byte of a request: the direction, whose request it is, and to whom. */
#define USB_TO_DEVICE       0x00
#define USB_FROM_DEVICE     0x80
#define USB_STANDARD        0x00
#define USB_CLASS           0x20
#define USB_ON_DEVICE       0x00
#define USB_ON_INTERFACE    0x01
#define USB_ON_ENDPOINT     0x02
#define USB_ON_OTHER        0x03        /* a port of a hub */

enum usb_request {
    USB_GET_STATUS = 0, USB_CLEAR_FEATURE = 1, USB_SET_FEATURE = 3, USB_GET_DESCRIPTOR = 6,
    USB_SET_CONFIGURATION = 9, USB_SET_INTERFACE = 11, USB_SET_HUB_DEPTH = 12,
};

#define USB_CLASS_HID       0x03
#define USB_CLASS_HUB       0x09

enum usb_endpoint_type { USB_CONTROL, USB_ISOCHRONOUS, USB_BULK, USB_INTERRUPT };

struct usb_endpoint {
    u8 address;                 /* with USB_FROM_DEVICE for input */
    u8 interval;                /* as in the descriptor */
    u8 burst;                   /* packets at once, less 1 */
    enum usb_endpoint_type type;
    u16 packet_size;
};

#define USB_MAX_ENDPOINTS   8
#define USB_MAX_INTERFACES  8
#define USB_MAX_PORTS       15          /* of a hub. A route has 4 bits for each */
#define USB_MAX_DEPTH       5           /* of hubs */

struct usb_interface {
    struct usb_device *device;
    u8 number;
    u32 class_code;             /* class, subclass and protocol, as in struct pci_device */
    unsigned endpoint_count;
    struct usb_endpoint endpoints[USB_MAX_ENDPOINTS];
    const u8 *descriptors;      /* those that follow that of the interface */
    size_t descriptors_size;
    const struct usb_driver *driver;    /* NULL if none has taken it */
    void *driver_data;
};

struct usb_device {
    struct usb_host *host;
    struct usb_hub *parent;
    unsigned port;              /* of the parent, from 1 */
    enum usb_speed speed;
    u16 vendor, product;
    u8 device_class;
    char name[24];              /* the host and the ports that lead there: 0-2.1 */
    bool gone;                  /* it was pulled out */
    unsigned interface_count;
    struct usb_interface interfaces[USB_MAX_INTERFACES];
    u8 *configuration;
    size_t configuration_size;
    struct usb_hub *hub;        /* if it is one */
    void *host_data;
};

/* ----------------------------------------------------------------- drivers -- */

#define USB_ANY 0xFFFF

/* The same as struct pci_id, so that the same tool can read it from a module. */
struct usb_id {
    u16 vendor, product;
    u32 class_code, class_mask;
};

struct usb_driver {
    const char *name;
    const struct usb_id *ids;   /* the last one is all zero */
    /* Take an interface: returns 0, or a negative errno to leave it. */
    int (*probe)(struct usb_interface *interface);
    /* Forget it. The device may be gone already. */
    void (*remove)(struct usb_interface *interface);
    struct list_head list;
};

/* As MODULE_PCI_TABLE() in pci.h. */
#ifdef MODULE
#define MODULE_USB_TABLE(list) \
    extern __typeof__(list) __usb_ids __attribute__((alias(#list)))
#else
#define MODULE_USB_TABLE(list) struct usb_id
#endif

void usb_register_driver(struct usb_driver *driver);
void usb_unregister_driver(struct usb_driver *driver);

void usb_queue_work(struct work *work);
void usb_cancel_work(struct work *work);

/* A request with up to a page of data. Returns the number of bytes that were transferred, or
 * a negative errno: -EPIPE if the device does not know the request. */
int usb_control(struct usb_device *dev, u8 type, u8 request, u16 value, u16 index, void *data,
                u16 length);

/* Data for or from an endpoint, which is done later. */
struct usb_transfer {
    struct usb_device *device;
    const struct usb_endpoint *endpoint;
    void *data;                 /* from kmalloc() or the page allocator */
    u32 length;
    /* Called with interrupts off. It may submit the transfer again. */
    void (*done)(struct usb_transfer *transfer);
    void *private;

    int status;                 /* 0 or a negative errno. After one, nothing works until
                                 * usb_clear_halt() */
    u32 actual;                 /* bytes that were transferred */

    /* For the host. */
    struct list_head list;
    unsigned first, count;
};

int usb_open(struct usb_device *dev, const struct usb_endpoint *endpoint);
int usb_submit(struct usb_transfer *transfer);
/* Also ends transfers that are on their way, without calling `done`. */
int usb_clear_halt(struct usb_device *dev, const struct usb_endpoint *endpoint);
/* When this returns, no transfer of the endpoint is on its way, and `done` is not called
 * for those that were. */
void usb_close(struct usb_device *dev, const struct usb_endpoint *endpoint);

/* Look for what is done now, and call `done` for it. Under a spinlock that is the way to wait.
 * There, with interrupts on, usb_clear_halt() and usb_control() without data work too, as
 * long as nothing else makes requests to the same device. */
void usb_poll(struct usb_device *dev);

/* ------------------------------------------------------------- controllers -- */

struct usb_port_status {
    bool connected, enabled, resetting;
    bool connection_changed;    /* since the last time */
    enum usb_speed speed;       /* if it is enabled */
};

struct usb_hub_ops {
    /* Also acknowledges all changes. */
    int (*port_status)(struct usb_hub *hub, unsigned port, struct usb_port_status *status);
    int (*port_reset)(struct usb_hub *hub, unsigned port);
};

struct usb_hub {
    struct usb_host *host;
    struct usb_device *device;  /* NULL for the ports of the controller itself */
    const struct usb_hub_ops *ops;
    unsigned depth;             /* 0 for the ports of the controller */
    unsigned ports;
    struct usb_device **children;       /* by port, from 1 */
    u32 changed[8];             /* ports to look at, each as a bit */
    struct work work;
    void *private;
};

struct usb_host_ops {
    struct usb_hub_ops ports;
    /* Give a new device an address. Its control endpoint works then. */
    int (*add_device)(struct usb_device *dev);
    /* No transfer is on its way after this. */
    void (*remove_device)(struct usb_device *dev);
    int (*set_control_size)(struct usb_device *dev, unsigned packet_size);
    /* Tell it that the device is a hub. `think_time` is from its descriptor. */
    int (*set_hub)(struct usb_device *dev, unsigned ports, unsigned think_time);
    /* The functions above with the same names. */
    int (*control)(struct usb_device *dev, u8 type, u8 request, u16 value, u16 index,
                   void *data, u16 length);
    int (*open)(struct usb_device *dev, const struct usb_endpoint *endpoint);
    int (*submit)(struct usb_transfer *transfer);
    int (*clear_halt)(struct usb_device *dev, const struct usb_endpoint *endpoint);
    void (*close)(struct usb_device *dev, const struct usb_endpoint *endpoint);
    void (*poll)(struct usb_host *host);
};

struct usb_host {
    const struct usb_host_ops *ops;
    unsigned ports;
    void *private;

    /* Not for the driver. */
    unsigned number;
    struct usb_hub hub;
    struct list_head list;
};

int usb_host_add(struct usb_host *host);
/* All of its devices are gone after this. May sleep. */
void usb_host_remove(struct usb_host *host);

/* Something happened at a port. From an interrupt handler. */
void usb_port_changed(struct usb_hub *hub, unsigned port);

#endif /* USB_H */
