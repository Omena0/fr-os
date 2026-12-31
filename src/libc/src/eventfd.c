/*
 * eventfd.c - eventfd(2) and its two helpers.
 */
#include <sys/eventfd.h>
#include <unistd.h>

extern int sys_eventfd2(unsigned int initval, int flags);

int eventfd(unsigned int initval, int flags)
{
    return sys_eventfd2(initval, flags);
}

int eventfd_read(int fd, eventfd_t *value)
{
    return read(fd, value, sizeof(*value)) == sizeof(*value) ? 0 : -1;
}

int eventfd_write(int fd, eventfd_t value)
{
    return write(fd, &value, sizeof(value)) == sizeof(value) ? 0 : -1;
}
