# PCI and Virtio Devices

## Overview

At boot, `pci_init()` in `src/kernel/drivers/pci/pci.c` walks the buses from bus 0 through
every bridge and makes a `struct pci_device` of each function it finds. PCI Express
devices are found in the same way. The addresses that the firmware has given to the
devices are used as they are.

The log lists each device with its position, its vendor and device number, and its class:

```
pci  00:04.0 1af4:1001 class 010000
```

The interface is `src/kernel/include/pci.h`.

## Writing a Driver

A driver says which devices it is for and registers itself during boot, after
`pci_init()`:

```c
static const struct pci_id ids[] = {
    { .vendor = 0x8086, .device = 0x100E },
    { .vendor = PCI_ANY, .device = PCI_ANY,         /* or anything of a class */
      .class_code = 0x010601, .class_mask = 0xFFFFFF },
    { 0 },
};

static const struct pci_driver driver = {
    .name = "example", .ids = ids, .probe = example_probe,
};

static int example_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

module_init(example_init);
```

`module_init()` is all it takes to have a driver: the kernel runs every function that is named that way, after it has found the devices.

The driver can also be a [module](../kernel/module-system.md). It then needs a `remove` function that stops the device, `pci_unregister_driver()` in its `module_exit()`, and after the list of devices

```c
MODULE_PCI_TABLE(ids);
```

which is enough for the kernel to load it when there is such a device. The build collects the lists of all modules in `/lib/modules/modules.devices`, and those of the modules in the initrd in a file there (`tools/modules_index.py`, `src/kernel/module/devices.c`).

`probe` is called for every matching device that has no driver yet. It returns 0 to take
the device, or a negative errno to leave it. In `probe`:

1. `pci_enable()` lets the device answer to its addresses and access memory.
2. `pci_map_bar()` maps registers, uncached. Use `volatile` pointers for them. An I/O BAR
   is not mapped: `bars[n].base` is its first port.
3. `pci_irq_request()` calls a function for each interrupt: see [interrupt-handling.md](../kernel/interrupt-handling.md). The device sends a message if it can, and uses its line if not. `pci_irq_free()` ends that.
4. `pci_find_capability()` finds other entries in the configuration space.
5. `pci_dev->driver_data` is for the driver.

Memory for the device comes from `pmm_alloc_pages()`, which gives contiguous pages.
`page_to_phys()` is the address for the device and `phys_to_virt()` the one for the
kernel. For memory that already exists, `kernel_ptr_to_phys()` gives the address of any
kernel pointer. Only the page it points into is known to be contiguous.

## Virtio

`src/kernel/include/virtio.h` is the common part of all virtio devices: finding the
registers, agreeing on features, and queues. It needs version 1 of virtio, which QEMU has
by default.

```c
virtio_open(&vdev, pci_dev, FEATURES_I_WANT);   /* vdev.features: what it became */
vq = virtqueue_create(&vdev, 0, 128);
virtio_start(&vdev);

virtqueue_add(vq, buffers, count, request);     /* any number of times */
virtqueue_notify(vq);
while ((request = virtqueue_take(vq, &written)) != NULL)
    finish(request);
```

The buffers of a request belong to the device until `virtqueue_take()` returns it. If a
device stops answering, `virtio_reset()` is the only way to get them back.

`src/kernel/drivers/block/virtio_blk.c` is an example of a whole driver, and
`src/kernel/drivers/video/virtio_gpu.c` of one that uses interrupts.

## Not Implemented

- More than one message (MSI, MSI-X) for a device.
- The configuration space of PCI Express beyond the first 256 bytes. ACPI says where it
  is, and the kernel does not read ACPI. Reads there give all ones.
- Addresses for devices that the firmware has left without any, and hotplug.

## Related Documents

- [kernel-drivers.md](kernel-drivers.md)
- [storage-driver.md](storage-driver.md)
- [hotplug.md](hotplug.md)
