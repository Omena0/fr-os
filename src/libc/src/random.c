/*
 * random.c - random numbers from the kernel.
 */
#include <errno.h>
#include <sys/random.h>

#define GETENTROPY_MAX 256

extern ssize_t sys_getrandom(void *buf, size_t size, unsigned flags);

ssize_t getrandom(void *buf, size_t size, unsigned flags)
{
    return sys_getrandom(buf, size, flags);
}

int getentropy(void *buf, size_t size)
{
    if (size > GETENTROPY_MAX) {
        errno = EIO;
        return -1;
    }
    return getrandom(buf, size, 0) == (ssize_t)size ? 0 : -1;
}
