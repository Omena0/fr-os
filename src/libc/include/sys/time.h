/*
 * sys/time.h — time types and gettimeofday.
 *
 * The timespec and timeval structs are defined in the kernel ABI; this header
 * re-exports them under the POSIX names and adds the gettimeofday wrapper.
 */
#ifndef SYS_TIME_H
#define SYS_TIME_H

#include <uapi/syscall.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

int gettimeofday(struct timeval *tv, void *tz);
int utimes(const char *path, const struct timeval times[2]);
int setitimer(int which, const struct itimerval *value, struct itimerval *old);
int getitimer(int which, struct itimerval *value);

#ifdef __cplusplus
}
#endif

#endif /* SYS_TIME_H */
