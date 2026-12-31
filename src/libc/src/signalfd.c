/*
 * signalfd.c - signalfd(2).
 */
#include <sys/signalfd.h>

extern int sys_signalfd4(int fd, const sigset_t *mask, int flags);

int signalfd(int fd, const sigset_t *mask, int flags)
{
    return sys_signalfd4(fd, mask, flags);
}
