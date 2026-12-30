/*
 * select.c - select(2) over SYS_select.
 */
#include <sys/select.h>

extern int sys_select(int nfds, fd_set *readfds, fd_set *writefds,
                      fd_set *exceptfds, struct timeval *timeout);

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
           struct timeval *timeout)
{
    return sys_select(nfds, readfds, writefds, exceptfds, timeout);
}