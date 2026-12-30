/*
 * sys/select.h - multiplexed descriptor wait (select(2)).
 */
#ifndef SYS_SELECT_H
#define SYS_SELECT_H

#include <uapi/syscall.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
           struct timeval *timeout);

#ifdef __cplusplus
}
#endif

#endif /* SYS_SELECT_H */