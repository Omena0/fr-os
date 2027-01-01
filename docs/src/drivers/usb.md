# USB

USB 1 to 3 through xHCI, the kind of controller that PCs have had since about 2012. Hubs, keyboards, mice, tablets, sticks and disks work, and can come and go at any time.

| Module | Source in `src/kernel/drivers/usb/` | |
|---|---|---|
| `usbcore` | `device.c`, `driver.c`, `hub.c` | Finds out what a device is, and which driver it gets |
| `xhci` | `xhci.c`, `xhci.h` | The controller |
| `usbhid` | `hid/` | Keyboards, mice and tablets |
| `usbstorage` | `storage.c` | Sticks, disks and card readers |

`lsusb` lists the devices, from `/proc/usb`. That has a line for each interface: the place of the device, its ids, its speed in Mbit/s, the number of the interface, its class and its driver. A place such as `0-5.2` is port 2 of the hub at port 5 of controller 0.

## How it works

Everything that has to wait for a device runs in one kernel thread, `usb` (`worker.h`). So no lock is needed for what is connected, and a driver does not have to expect to be removed while it starts. An interrupt handler only finishes transfers and queues work.

1. A port changes. The controller interrupts, or a hub reports it, and `usb_port_changed()` queues work for the hub.
2. The thread waits until the plug sits still, resets the port, gives the device an address and reads its descriptors.
3. Each interface is offered to all drivers. If none takes it, a second thread, `usb-loader`, loads the modules that are for such a device. It is another one because loading can wait for the removal of a module, which waits for the first thread.

When a device is pulled out, its drivers get `remove()`, and all requests to it are `-ENODEV`.

## Writing a driver

```c
#include <module.h>
#include <usb.h>

MODULE_DEPENDS("usbcore");

static const struct usb_id ids[] = {
    { .vendor = USB_ANY, .product = USB_ANY, .class_code = 0x080650, .class_mask = 0xFFFFFF },
    { 0 },
};
MODULE_USB_TABLE(ids);          /* load this module when there is such a device */

static struct usb_driver driver = {
    .name = "example", .ids = ids, .probe = example_probe, .remove = example_remove,
};
```

`usb_register_driver()` and `usb_unregister_driver()` go into the init and exit functions.

- `usb_control()` makes a request and waits for it. Only in `probe`, `remove` and work of `usb_queue_work()`.
- `usb_open()` prepares an endpoint. Then `usb_submit()` starts a transfer, whose `done` function is called from an interrupt and may submit it again.
- After an error nothing more is transferred until `usb_clear_halt()`, which has to wait, so `done` queues work for it.
- Under a spinlock, which is how filesystems call a disk, wait with `usb_poll()` until `done` was called. `usb_clear_halt()`, and `usb_control()` without data, work there too.
- `usb_close()` ends all transfers. After it, `done` is not called any more. `remove` has to close what it opened, and then to call `usb_cancel_work()` for its work.

## Keyboards and mice

They describe the format of their reports themselves. `hid/report.c` reads that, so keyboards with a bit for each key and mice with 12 or 16 bits work too. It gives what it finds to the [input layer](input-driver.md). Joysticks and touchpads are ignored.

## Disks

A disk is `/dev/sda` and so on, and is mounted with `mount /dev/sda /somewhere`. Nothing is partitioned yet, so the filesystem has to be on the whole disk. `umount` writes everything, and the disk can be pulled out after it.

If it is pulled out before, all further access is an error, and what was not written is lost. `umount` still works, and the name of the disk is free after that (`block_disconnect()` and `block_get()` in `block.h`).

They are driven through the bulk-only transport, which all of them know. A request that fails is tried three times, after a reset if the transport was the reason.

## Tests

- `make input-smoke` uses a keyboard, a mouse, a tablet and a hub in QEMU, pulls out a keyboard while a key is down, and unloads all modules.
- `make usb-disks` plugs disks in and pulls them out, also while they are mounted, and has one that fails once, one with large blocks and one that is read-only.
- `tests/hid_report.py`, part of `make test-harnesses`, tries descriptions of real kinds of devices, and many that are damaged.

## Not there yet

- The root filesystem on a USB disk: devices are found only after it is mounted.
- A card reader notices only when it is plugged in whether there is a card.
- Sound, network and everything else.
- Isochronous transfers, saving power, and streams.
- Older controllers (UHCI, OHCI, EHCI).

## Related Documents

- [pci.md](pci.md)
- [input-driver.md](input-driver.md)
- [../kernel/module-system.md](../kernel/module-system.md)
