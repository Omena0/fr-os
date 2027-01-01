/*
 * sys/module.h - loading parts of the kernel, and removing them.
 */
#ifndef _SYS_MODULE_H
#define _SYS_MODULE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load the module at `image`, or in the file `fd`. `params` is as in "irq=5 name=\"a b\"".
 * ENOEXEC means that it is no module for this kernel, and the kernel's log has more about
 * any error. What it needs is loaded from /lib/modules. `flags` has to be 0. */
int init_module(const void *image, size_t size, const char *params);
int finit_module(int fd, const char *params, int flags);

/* EBUSY if something uses the module, or it cannot be removed. */
int delete_module(const char *name, unsigned int flags);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_MODULE_H */
