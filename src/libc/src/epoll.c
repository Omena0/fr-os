/*
 * epoll.c - event poll (epoll(2)).
 */
#include <errno.h>
#include <sys/epoll.h>

extern int sys_epoll_create1(int flags);
extern int sys_epoll_ctl(int epfd, int op, int fd, struct epoll_event *event);
extern int sys_epoll_wait(int epfd, struct epoll_event *events, int maxevents,
                          int timeout);
extern int sys_epoll_pwait(int epfd, struct epoll_event *events, int maxevents,
                           int timeout, const sigset_t *sigmask,
                           size_t sigsetsize);

int epoll_create(int size)
{
    if (size <= 0) {
        errno = EINVAL;
        return -1;
    }
    return sys_epoll_create1(0);
}

int epoll_create1(int flags)
{
    return sys_epoll_create1(flags);
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event *event)
{
    return sys_epoll_ctl(epfd, op, fd, event);
}

int epoll_wait(int epfd, struct epoll_event *events, int maxevents,
               int timeout)
{
    return sys_epoll_wait(epfd, events, maxevents, timeout);
}

int epoll_pwait(int epfd, struct epoll_event *events, int maxevents,
                int timeout, const sigset_t *sigmask)
{
    return sys_epoll_pwait(epfd, events, maxevents, timeout, sigmask,
                           sizeof(sigset_t));
}
