/*
 * usbhid.c - keyboards, mice and tablets on USB. See hid.h.
 */
#include "hid.h"
#include <input.h>
#include <klog.h>
#include <module.h>
#include <uapi/errno.h>
#include <usb.h>
#include <vmm.h>
#include <wait.h>

MODULE_DESCRIPTION("USB keyboards, mice and tablets");
MODULE_DEPENDS("usbcore");

KLOG_SUBSYSTEM("usbhid");

enum hid_request { HID_SET_REPORT = 0x09, HID_SET_IDLE = 0x0A, HID_SET_PROTOCOL = 0x0B };
#define REPORT_OUTPUT       2
#define PROTOCOL_REPORT     1
#define SUBCLASS_BOOT(c)    (((c) >> 8 & 0xFF) == 1)    /* it can also act as a simple one */

#define REPAIR_DELAY_US     50000

struct hid_device {
    struct usb_interface *interface;
    const struct usb_endpoint *input;
    struct hid hid;
    struct usb_transfer transfer;
    size_t size;                /* of the buffer for reports */
    struct keyboard keyboard;
    unsigned leds;
    struct work show_leds, repair;
};

static int request(struct hid_device *h, enum hid_request what, u16 value, void *data, u16 length)
{
    return usb_control(h->interface->device, USB_TO_DEVICE | USB_CLASS | USB_ON_INTERFACE,
                       (u8)what, value, h->interface->number, data, length);
}

/* -------------------------------------------------------------- lights ----- */

static void set_leds(struct keyboard *keyboard, unsigned leds)
{
    struct hid_device *h = list_entry(keyboard, struct hid_device, keyboard);

    __atomic_store_n(&h->leds, leds, __ATOMIC_RELEASE);
    usb_queue_work(&h->show_leds);
}

static void show_leds(struct work *work)
{
    struct hid_device *h = list_entry(work, struct hid_device, show_leds);
    u8 report[HID_MAX_REPORT];
    size_t size = hid_leds(&h->hid, __atomic_load_n(&h->leds, __ATOMIC_ACQUIRE), report);
    size_t skip = report[0] ? 0 : 1;

    if (size)
        request(h, HID_SET_REPORT, (u16)(REPORT_OUTPUT << 8 | report[0]), report + skip,
                (u16)(size - skip));
}

/* ------------------------------------------------------------- reports ----- */

static void report_arrived(struct usb_transfer *t)
{
    struct hid_device *h = t->private;

    if (t->status == 0) {
        hid_input(&h->hid, t->data, t->actual);
        if (usb_submit(t) == 0)
            return;
    }
    usb_queue_work(&h->repair);
}

/* Something went wrong. Often it was pulled out, and then we are removed soon. */
static void repair(struct work *work)
{
    struct hid_device *h = list_entry(work, struct hid_device, repair);
    struct usb_device *dev = h->interface->device;

    wait_sleep_us(REPAIR_DELAY_US);
    if (usb_clear_halt(dev, h->input) < 0 || usb_submit(&h->transfer) < 0)
        klog(KLOG_DEBUG, "%s: does not work any more", dev->name);
}

/* -------------------------------------------------------------- driver ----- */

/* The length of the description of the reports, or 0. */
static u16 description_size(const struct usb_interface *i)
{
    const u8 *at = i->descriptors, *end = at + i->descriptors_size;

    for (; at + 2 <= end && at[0] >= 2 && at + at[0] <= end; at += at[0])
        if (at[1] == USB_DESC_HID && at[0] >= 9 && at[6] == USB_DESC_HID_REPORT)
            return (u16)(at[7] | at[8] << 8);
    return 0;
}

static int read_description(struct hid_device *h)
{
    struct usb_interface *i = h->interface;
    u16 size = description_size(i);
    u8 *data;
    int rc;

    if (!size || size > PAGE_SIZE)
        return -EINVAL;
    data = kmalloc(size);
    if (!data)
        return -ENOMEM;
    rc = usb_control(i->device, USB_FROM_DEVICE | USB_STANDARD | USB_ON_INTERFACE,
                     USB_GET_DESCRIPTOR, USB_DESC_HID_REPORT << 8, i->number, data, size);
    if (rc >= 0)
        rc = hid_parse(&h->hid, data, (size_t)rc);
    kfree(data, size);
    return rc;
}

static int start(struct hid_device *h)
{
    struct usb_interface *i = h->interface;
    size_t packet;
    int rc;

    for (unsigned n = 0; n < i->endpoint_count && !h->input; n++)
        if (i->endpoints[n].type == USB_INTERRUPT && i->endpoints[n].address & USB_FROM_DEVICE)
            h->input = &i->endpoints[n];
    if (!h->input || !h->input->packet_size)
        return -ENODEV;
    rc = read_description(h);
    if (rc < 0)
        return rc;
    /* A device does not have to know these. */
    if (SUBCLASS_BOOT(i->class_code))
        request(h, HID_SET_PROTOCOL, PROTOCOL_REPORT, NULL, 0);
    request(h, HID_SET_IDLE, 0, NULL, 0);       /* say something only when it changes */

    packet = h->input->packet_size;
    h->size = (MAX(h->hid.input_size, (size_t)1) + packet - 1) / packet * packet;
    h->transfer = (struct usb_transfer){
        .device = i->device, .endpoint = h->input, .data = kmalloc(h->size),
        .length = (u32)h->size, .done = report_arrived, .private = h,
    };
    if (!h->transfer.data)
        return -ENOMEM;
    return usb_open(i->device, h->input);
}

static void hid_free(struct hid_device *h)
{
    if (h->transfer.data)
        kfree(h->transfer.data, h->size);
    kfree(h, sizeof(*h));
}

static int hid_probe(struct usb_interface *interface)
{
    struct hid_device *h = kmalloc_zeroed(sizeof(*h));
    int rc;

    if (!h)
        return -ENOMEM;
    h->interface = interface;
    work_init(&h->show_leds, show_leds);
    work_init(&h->repair, repair);
    rc = start(h);
    if (rc < 0) {
        hid_free(h);
        return rc;
    }
    interface->driver_data = h;
    h->keyboard = (struct keyboard){ .name = "USB keyboard", .set_leds = set_leds };
    if (h->hid.has_keys)
        keyboard_register(&h->keyboard);
    if (h->hid.has_pointer)
        pointer_register("USB mouse");
    klog(KLOG_INFO, "%s, interface %u:%s%s", interface->device->name, interface->number,
         h->hid.has_keys ? " keys" : "", h->hid.has_pointer ? " pointer" : "");
    rc = usb_submit(&h->transfer);
    if (rc < 0)
        usb_queue_work(&h->repair);
    return 0;
}

static void hid_remove(struct usb_interface *interface)
{
    struct hid_device *h = interface->driver_data;

    usb_close(interface->device, h->input);
    if (h->hid.has_keys)
        keyboard_unregister(&h->keyboard);
    if (h->hid.has_pointer)
        pointer_unregister();
    usb_cancel_work(&h->show_leds);
    usb_cancel_work(&h->repair);
    hid_free(h);
}

static const struct usb_id ids[] = {
    { .vendor = USB_ANY, .product = USB_ANY, .class_code = USB_CLASS_HID << 16,
      .class_mask = 0xFF0000 },
    { 0 },
};
MODULE_USB_TABLE(ids);

static struct usb_driver driver = {
    .name = "usbhid", .ids = ids, .probe = hid_probe, .remove = hid_remove,
};

static int usbhid_init(void)
{
    usb_register_driver(&driver);
    return 0;
}

static void usbhid_exit(void)
{
    usb_unregister_driver(&driver);
}

module_init(usbhid_init);
module_exit(usbhid_exit);
