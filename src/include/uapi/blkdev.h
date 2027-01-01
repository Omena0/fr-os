/*
 * uapi/blkdev.h - ioctl(2) requests for block devices. The values are those of Linux.
 */
#ifndef UAPI_BLKDEV_H
#define UAPI_BLKDEV_H

#define BLKROGET        0x125E          /* int: whether it is read-only */
#define BLKFLSBUF       0x1261          /* write what the device has in its cache */
#define BLKSSZGET       0x1268          /* int: bytes in a sector */
#define BLKGETSIZE64    0x80081272      /* uint64_t: bytes on the device */

#endif /* UAPI_BLKDEV_H */
