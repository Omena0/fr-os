/*
 * sys/time.h — time types, and the clock in microseconds.
 *
 * The timespec and timeval structs are defined in the kernel ABI; this header
 * re-exports them under the POSIX names.
 */
#ifndef SYS_TIME_H
#define SYS_TIME_H

#include <uapi/syscall.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

int gettimeofday(struct timeval *tv, void *tz);
int settimeofday(const struct timeval *tv, const void *tz);
int adjtime(const struct timeval *delta, struct timeval *left);
int utimes(const char *path, const struct timeval times[2]);
int setitimer(int which, const struct itimerval *value, struct itimerval *old);
int getitimer(int which, struct itimerval *value);

#define timerclear(t)       ((t)->tv_sec = (t)->tv_usec = 0)
#define timerisset(t)       ((t)->tv_sec || (t)->tv_usec)
#define timercmp(a, b, op)  ((a)->tv_sec == (b)->tv_sec ? (a)->tv_usec op (b)->tv_usec \
                                                        : (a)->tv_sec op (b)->tv_sec)
#define timeradd(a, b, sum)                                 \
    do {                                                    \
        (sum)->tv_sec = (a)->tv_sec + (b)->tv_sec;          \
        (sum)->tv_usec = (a)->tv_usec + (b)->tv_usec;       \
        if ((sum)->tv_usec >= 1000000) {                    \
            (sum)->tv_sec++;                                \
            (sum)->tv_usec -= 1000000;                      \
        }                                                   \
    } while (0)
#define timersub(a, b, rest)                                \
    do {                                                    \
        (rest)->tv_sec = (a)->tv_sec - (b)->tv_sec;         \
        (rest)->tv_usec = (a)->tv_usec - (b)->tv_usec;      \
        if ((rest)->tv_usec < 0) {                          \
            (rest)->tv_sec--;                               \
            (rest)->tv_usec += 1000000;                     \
        }                                                   \
    } while (0)

#ifdef __cplusplus
}
#endif

#endif /* SYS_TIME_H */
