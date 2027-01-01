/*
 * driver.c - which driver is for which interface, and the thread that all of USB runs in.
 * See usb.h.
 */
#include "core.h"
#include <export.h>
#include <klog.h>
#include <module.h>
#include <procfs.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("usb");

/* Loading a module may have to wait until another one is removed, and that one may wait for
 * us. So there is a second thread for it. Each load has a reference to this module, as
 * removing it waits for that thread. */
static struct worker worker, loader;
static struct list_head drivers = LIST_HEAD_INIT(drivers);      /* only in our thread */

int usb_drivers_start(void)
{
    int rc = worker_start(&worker, "usb");

    if (rc < 0)
        return rc;
    rc = worker_start(&loader, "usb-loader");
    if (rc < 0)
        worker_stop(&worker);
    return rc;
}

void usb_drivers_stop(void)
{
    worker_stop(&loader);
    worker_stop(&worker);
}

void usb_queue_work(struct work *work)
{
    worker_queue(&worker, work);
}
EXPORT_SYMBOL(usb_queue_work);

void usb_cancel_work(struct work *work)
{
    worker_cancel(&worker, work);
}
EXPORT_SYMBOL(usb_cancel_work);

/* --------------------------------------------------------------- matching --- */

static bool driver_matches(const struct usb_driver *driver, const struct usb_interface *i)
{
    for (const struct usb_id *id = driver->ids; id->vendor; id++)
        if ((id->vendor == USB_ANY || id->vendor == i->device->vendor) &&
            (id->product == USB_ANY || id->product == i->device->product) &&
            ((id->class_code ^ i->class_code) & id->class_mask) == 0)
            return true;
    return false;
}

static void set_driver(struct usb_interface *interface, const struct usb_driver *driver)
{
    u64 flags = usb_tree_lock();

    interface->driver = driver;
    usb_tree_unlock(flags);
}

static void try_driver(struct usb_driver *driver, struct usb_interface *interface)
{
    int rc;

    if (interface->driver || interface->device->gone || !driver_matches(driver, interface))
        return;
    set_driver(interface, driver);
    rc = driver->probe(interface);
    if (rc < 0) {
        set_driver(interface, NULL);
        interface->driver_data = NULL;
        klog(KLOG_INFO, "%s, interface %u: %s does not take it: %d", interface->device->name,
             interface->number, driver->name, rc);
    }
}

static void leave(struct usb_interface *interface)
{
    if (!interface->driver)
        return;
    interface->driver->remove(interface);
    set_driver(interface, NULL);
    interface->driver_data = NULL;
}

/* ---------------------------------------------------------------- loading --- */

struct load {
    struct work work;
    struct device_id id;
};

static void load(struct work *work)
{
    struct load *l = list_entry(work, struct load, work);

    modules_load_for("usb", &l->id);
    kfree(l, sizeof(*l));
    module_put(THIS_MODULE);
}

void usb_drivers_find(struct usb_device *dev)
{
    struct usb_driver *driver;

    for (unsigned i = 0; i < dev->interface_count; i++) {
        struct usb_interface *interface = &dev->interfaces[i];
        struct load *l;

        list_for_each_entry(driver, &drivers, list)
            try_driver(driver, interface);
        if (interface->driver)
            continue;
        l = kmalloc(sizeof(*l));
        if (!l)
            continue;
        if (!module_get(THIS_MODULE)) {
            kfree(l, sizeof(*l));
            continue;
        }
        work_init(&l->work, load);
        l->id = (struct device_id){ dev->vendor, dev->product, interface->class_code };
        worker_queue(&loader, &l->work);
    }
}

void usb_drivers_leave(struct usb_device *dev)
{
    for (unsigned i = 0; i < dev->interface_count; i++)
        leave(&dev->interfaces[i]);
}

/* ------------------------------------------------------------ registration -- */

/* A driver that comes or goes. */
struct change {
    struct work work;
    struct usb_driver *driver;
};

static void try_interface(struct usb_interface *interface, void *driver)
{
    try_driver(driver, interface);
}

static void driver_comes(struct work *work)
{
    struct change *change = list_entry(work, struct change, work);

    list_add_tail(&change->driver->list, &drivers);
    usb_for_each_interface(try_interface, change->driver);
    kfree(change, sizeof(*change));
}

static void leave_interface(struct usb_interface *interface, void *driver)
{
    if (interface->driver == driver)
        leave(interface);
}

static void driver_goes(struct work *work)
{
    struct change *change = list_entry(work, struct change, work);

    list_del(&change->driver->list);
    usb_for_each_interface(leave_interface, change->driver);
}

/* Does not wait, as the thread may not run yet. */
void usb_register_driver(struct usb_driver *driver)
{
    struct change *change = kmalloc(sizeof(*change));

    list_init(&driver->list);
    if (!change) {
        klog(KLOG_ERROR, "no memory for the driver %s", driver->name);
        return;
    }
    work_init(&change->work, driver_comes);
    change->driver = driver;
    worker_queue(&worker, &change->work);
}
EXPORT_SYMBOL(usb_register_driver);

void usb_unregister_driver(struct usb_driver *driver)
{
    struct change change = { .driver = driver };

    work_init(&change.work, driver_goes);
    worker_run(&worker, &change.work);
}
EXPORT_SYMBOL(usb_unregister_driver);

/* ------------------------------------------------------------------- hosts -- */

struct host_change {
    struct work work;
    struct usb_host *host;
};

static void look_at_ports(struct work *work)
{
    struct host_change *change = list_entry(work, struct host_change, work);

    usb_hosts_add(change->host);
    if (usb_hub_init(&change->host->hub, change->host->ports) < 0)
        klog(KLOG_ERROR, "no memory for the ports of a controller");
    for (unsigned port = 1; port <= change->host->hub.ports; port++)
        usb_port_changed(&change->host->hub, port);
    kfree(change, sizeof(*change));
}

static void forget_host(struct work *work)
{
    struct usb_host *host = list_entry(work, struct host_change, work)->host;

    usb_hosts_remove(host);
    usb_hub_destroy(&host->hub);
}

int usb_host_add(struct usb_host *host)
{
    static unsigned count;
    struct host_change *change = kmalloc(sizeof(*change));

    if (!change)
        return -ENOMEM;
    host->number = count++;
    host->hub.host = host;
    host->hub.ops = &host->ops->ports;
    work_init(&change->work, look_at_ports);
    change->host = host;
    worker_queue(&worker, &change->work);
    return 0;
}
EXPORT_SYMBOL(usb_host_add);

void usb_host_remove(struct usb_host *host)
{
    struct host_change change = { .host = host };

    work_init(&change.work, forget_host);
    worker_run(&worker, &change.work);
}
EXPORT_SYMBOL(usb_host_remove);

/* ------------------------------------------------------------------ module -- */

MODULE_DESCRIPTION("USB devices and hubs");

static int usb_init(void)
{
    int rc = usb_drivers_start();

    if (rc < 0)
        return rc;
    usb_register_driver(&usb_hub_driver);
    if (procfs_add("usb", usb_show) < 0)
        klog(KLOG_WARN, "no memory for /proc/usb");
    return 0;
}

/* Nobody uses us, so there is no host and no other driver. */
static void usb_exit(void)
{
    procfs_remove("usb");
    usb_unregister_driver(&usb_hub_driver);
    usb_drivers_stop();
}

module_init(usb_init);
module_exit(usb_exit);
