/*
 * sys/sysmacros.h - taking device numbers apart.
 */
#ifndef SYS_SYSMACROS_H
#define SYS_SYSMACROS_H

#include <uapi/device.h>

#define major(dev)            DEV_MAJOR(dev)
#define minor(dev)            DEV_MINOR(dev)
#define makedev(major, minor) DEV_MAKE(major, minor)

#endif /* SYS_SYSMACROS_H */
