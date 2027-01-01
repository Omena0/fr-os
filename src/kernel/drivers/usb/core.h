/*
 * core.h - what the files of usbcore share.
 */
#ifndef USB_CORE_H
#define USB_CORE_H

#include <textbuf.h>
#include <usb.h>

/* device.c */
struct usb_device *usb_device_create(struct usb_hub *hub, unsigned port, enum usb_speed speed);
void usb_device_destroy(struct usb_device *dev);
void usb_for_each_interface(void (*fn)(struct usb_interface *interface, void *arg), void *arg);
/* Only our thread changes what is connected, and which drivers have it. It does so with this
 * lock, so that others can look. Turns interrupts off. */
u64 usb_tree_lock(void);
void usb_tree_unlock(u64 flags);
void usb_hosts_add(struct usb_host *host);
void usb_hosts_remove(struct usb_host *host);
void usb_show(struct textbuf *out);              /* /proc/usb */

/* driver.c */
int usb_drivers_start(void);
void usb_drivers_stop(void);
/* Find drivers for the interfaces of a new device, or load them. */
void usb_drivers_find(struct usb_device *dev);
void usb_drivers_leave(struct usb_device *dev);

/* hub.c */
/* Changes at its ports count from now on. */
int usb_hub_init(struct usb_hub *hub, unsigned ports);
void usb_hub_destroy(struct usb_hub *hub);      /* with everything that is connected to it */
extern struct usb_driver usb_hub_driver;

#endif /* USB_CORE_H */
