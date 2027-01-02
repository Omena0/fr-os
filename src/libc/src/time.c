/*
 * time.c - reading the clocks and sleeping by them.
 */
#include <time.h>
#include <errno.h>
#include <stdint.h>


extern int sys_clock_gettime(clockid_t clk_id, struct timespec *tp);
extern int sys_nanosleep(const struct timespec *req, struct timespec *rem);
extern int sys_clock_nanosleep(clockid_t clk_id, int flags,
                               const struct timespec *req,
                               struct timespec *rem);

int clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    return sys_clock_gettime(clk_id, tp);
}

int clock_getres(clockid_t clk_id, struct timespec *res)
{
    switch (clk_id) {
    case CLOCK_REALTIME:
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_BOOTTIME:
    case CLOCK_PROCESS_CPUTIME_ID:
    case CLOCK_THREAD_CPUTIME_ID:
        if (res) {
            res->tv_sec = 0;
            res->tv_nsec = 1;  /* 1ns resolution */
        }
        return 0;
    default:
        __errno = EINVAL;
        return -1;
    }
}

time_t time(time_t *t)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == -1)
        return (time_t)-1;
    if (t)
        *t = (time_t)ts.tv_sec;
    return (time_t)ts.tv_sec;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    struct timespec rem_val = {0,0};

    if (sys_nanosleep(req, rem ? &rem_val : NULL) < 0) {
        if (rem)
            *rem = rem_val;
        return -1;
    }

    if (rem)
        *rem = rem_val;
    return 0;
}

int clock_nanosleep(clockid_t clk_id, int flags, const struct timespec *req,
                    struct timespec *rem)
{
    return -sys_clock_nanosleep(clk_id, flags, req, rem);
}

int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;  /* timezone not supported */
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == -1)
        return -1;
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}

clock_t clock(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) < 0)
        return (clock_t)-1;
    return ts.tv_sec * CLOCKS_PER_SEC + ts.tv_nsec / (1000000000 / CLOCKS_PER_SEC);
}

int timespec_get(struct timespec *to, int base)
{
    return base == TIME_UTC && clock_gettime(CLOCK_REALTIME, to) == 0 ? base : 0;
}
