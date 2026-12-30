/*
 * poll.c - poll(2)/ppoll(2) over SYS_poll and SYS_ppoll.
 */
#include <poll.h>
#include <signal.h>

extern int sys_poll(struct pollfd *fds, unsigned long nfds, int timeout);
extern int sys_ppoll(struct pollfd *fds, unsigned long nfds,
                     const struct timespec *timeout, const sigset_t *sigmask,
                     size_t sigsetsize);

int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    return sys_poll(fds, nfds, timeout);
}

int ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *timeout,
          const sigset_t *sigmask)
{
    return sys_ppoll(fds, nfds, timeout, sigmask, sizeof(sigset_t));
}
