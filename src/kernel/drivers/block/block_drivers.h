/* block_drivers.h - what the boot sequence calls to find disks. */
#ifndef DRIVERS_BLOCK_DRIVERS_H
#define DRIVERS_BLOCK_DRIVERS_H

void ata_init(void);
void virtio_blk_init(void);     /* after pci_init() */

#endif
