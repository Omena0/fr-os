/*
 * sys/timerfd.h - a timer behind a descriptor (timerfd_create(2)).
 */
#ifndef SYS_TIMERFD_H
#define SYS_TIMERFD_H

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

int timerfd_create(clockid_t clock, int flags);
int timerfd_settime(int fd, int flags, const struct itimerspec *value,
                    struct itimerspec *old);
int timerfd_gettime(int fd, struct itimerspec *value);

#ifdef __cplusplus
}
#endif

#endif /* SYS_TIMERFD_H */
