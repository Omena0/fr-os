/*
 * device.h - device numbers, as stat(2) reports them in st_rdev. The numbers are
 * those of Linux.
 */
#ifndef UAPI_DEVICE_H
#define UAPI_DEVICE_H

#define DEV_MINOR_BITS 8
#define DEV_MAKE(major, minor) (((major) << DEV_MINOR_BITS) | (minor))
#define DEV_MAJOR(dev) ((dev) >> DEV_MINOR_BITS)
#define DEV_MINOR(dev) ((dev) & ((1u << DEV_MINOR_BITS) - 1))

#define DEV_NULL    DEV_MAKE(1u, 3u)
#define DEV_ZERO    DEV_MAKE(1u, 5u)
#define DEV_FULL    DEV_MAKE(1u, 7u)
#define DEV_RANDOM  DEV_MAKE(1u, 8u)
#define DEV_URANDOM DEV_MAKE(1u, 9u)     /* the same */
#define DEV_KMSG    DEV_MAKE(1u, 11u)    /* the messages of the kernel */
#define DEV_TTY     DEV_MAKE(5u, 0u)     /* the caller's controlling terminal */
#define DEV_CONSOLE DEV_MAKE(5u, 1u)
#define DEV_PTMX    DEV_MAKE(5u, 2u)
#define DEV_DISK_MINORS 16u             /* the disk, and room for its partitions */
#define DEV_DISK(n) DEV_MAKE(254u, (n) * DEV_DISK_MINORS)
#define DEV_PTS(n)  DEV_MAKE(136u, n)    /* pseudo-terminal n */

#endif /* UAPI_DEVICE_H */
