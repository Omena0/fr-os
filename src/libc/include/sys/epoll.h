/*
 * sys/epoll.h - wait for many descriptors (epoll(7)).
 */
#ifndef SYS_EPOLL_H
#define SYS_EPOLL_H

#include <signal.h>
#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

int epoll_create(int size);     /* `size` only has to be positive */
int epoll_create1(int flags);
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *event);
int epoll_wait(int epfd, struct epoll_event *events, int maxevents,
               int timeout);
int epoll_pwait(int epfd, struct epoll_event *events, int maxevents,
                int timeout, const sigset_t *sigmask);

#ifdef __cplusplus
}
#endif

#endif /* SYS_EPOLL_H */
