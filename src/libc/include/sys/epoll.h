/*
 * sys/epoll.h - event poll (epoll(2)).
 */
#ifndef SYS_EPOLL_H
#define SYS_EPOLL_H

#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

int epoll_create1(int flags);
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *event);
int epoll_wait(int epfd, struct epoll_event *events, int maxevents,
               int timeout);

#ifdef __cplusplus
}
#endif

#endif /* SYS_EPOLL_H */