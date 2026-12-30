/*
 * epoll.c - event poll (epoll(2)).
 */
#include <sys/epoll.h>

extern int sys_epoll_create1(int flags);
extern int sys_epoll_ctl(int epfd, int op, int fd, struct epoll_event *event);
extern int sys_epoll_wait(int epfd, struct epoll_event *events, int maxevents,
                          int timeout);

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