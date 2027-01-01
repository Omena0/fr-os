/*
 * module.c - loading parts of the kernel, and removing them.
 */
#include <sys/module.h>

extern int sys_init_module(const void *image, size_t size, const char *params);
extern int sys_finit_module(int fd, const char *params, int flags);
extern int sys_delete_module(const char *name, unsigned int flags);

int init_module(const void *image, size_t size, const char *params)
{
    return sys_init_module(image, size, params);
}

int finit_module(int fd, const char *params, int flags)
{
    return sys_finit_module(fd, params, flags);
}

int delete_module(const char *name, unsigned int flags)
{
    return sys_delete_module(name, flags);
}
