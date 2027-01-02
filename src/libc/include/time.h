/*
 * time.h — time types and the time functions libc provides.
 *
 * struct timespec and struct timeval are NOT defined here. They already exist
 * in <uapi/syscall.h>, which is the kernel's ABI header, and redefining them
 * here is not a harmless duplicate: the two definitions are the wire format
 * between user space and the kernel, so a struct that compiles in user space
 * but is a different size on the kernel side is a silent memory corruption
 * rather than a build error. One definition, in the header the kernel and libc
 * both include, is the only way to keep them provably identical.
 *
 * tv_sec and the sub-second field are both 64-bit. glibc uses long for tv_sec
 * and long for tv_nsec on 64-bit targets, which is the same thing, but the
 * kernel ABI pins them to fixed-width types so the layout does not depend on
 * the compiler's data model.
 */
#ifndef TIME_H
#define TIME_H

#include <stddef.h>
#include <stdint.h>

#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Of clock(). The number is the one that POSIX asks for. */
#define CLOCKS_PER_SEC 1000000L

#define TIME_UTC 1

typedef long time_t;
typedef long clock_t;
typedef int clockid_t;
typedef int timer_t;

struct sigevent;

/* Broken-down UTC calendar time. */
struct tm {
    int tm_sec;     /* 0..60 */
    int tm_min;     /* 0..59 */
    int tm_hour;    /* 0..23 */
    int tm_mday;    /* 1..31 */
    int tm_mon;     /* 0..11 */
    int tm_year;    /* years since 1900 */
    int tm_wday;    /* 0..6, Sunday = 0 */
    int tm_yday;    /* 0..365 */
    int tm_isdst;   /* always 0: no local time zone */
    long tm_gmtoff; /* seconds east of UTC. mktime() does not look at it */
    const char *tm_zone;
};

/* The CLOCK_* ids and struct itimerspec come from <uapi/syscall.h>. CLOCK_BOOTTIME and
 * CLOCK_MONOTONIC_RAW are the monotonic clock: the system is never suspended, and adjtimex()
 * only changes CLOCK_REALTIME. CLOCK_PROCESS_CPUTIME_ID and CLOCK_THREAD_CPUTIME_ID are the
 * CPU time that was used, and cannot be waited for. */

extern int  clock_gettime(clockid_t clk_id, struct timespec *tp);
/* Only CLOCK_REALTIME, and only by root. See also sys/timex.h. */
extern int  clock_settime(clockid_t clock, const struct timespec *ts);
extern int  clock_getres(clockid_t clk_id, struct timespec *res);
extern time_t time(time_t *t);
extern clock_t clock(void);     /* the CPU time of this process */
extern int  nanosleep(const struct timespec *req, struct timespec *rem);
/* Returns an error number, and does not set errno. */
extern int  clock_nanosleep(clockid_t clk_id, int flags,
                            const struct timespec *req, struct timespec *rem);
extern int  gettimeofday(struct timeval *tv, void *tz);

/* Timers that send a signal. `event` may be NULL, which means SIGALRM. */
extern int timer_create(clockid_t clock, struct sigevent *event, timer_t *timer);
extern int timer_settime(timer_t timer, int flags,
                         const struct itimerspec *value, struct itimerspec *old);
extern int timer_gettime(timer_t timer, struct itimerspec *value);
extern int timer_getoverrun(timer_t timer);
extern int timer_delete(timer_t timer);

/* UTC calendar conversion. There is no timezone database, so localtime() is
 * gmtime() and tm_isdst is always 0. */
extern struct tm *gmtime(const time_t *t);
extern struct tm *gmtime_r(const time_t *t, struct tm *out);
extern struct tm *localtime(const time_t *t);
extern struct tm *localtime_r(const time_t *t, struct tm *out);
extern time_t mktime(struct tm *tm);
extern time_t timegm(struct tm *tm);

/* They say that it is UTC. */
extern char *tzname[2];
extern long timezone;
extern int daylight;
extern void tzset(void);

extern double difftime(time_t t1, time_t t0);
extern size_t strftime(char *s, size_t max, const char *format,
                       const struct tm *tm);
/* Returns where it stopped in the text, or NULL if that is not as the format says. */
extern char *strptime(const char *text, const char *format, struct tm *tm);
extern int timespec_get(struct timespec *to, int base);
extern char *asctime(const struct tm *tm);
extern char *asctime_r(const struct tm *tm, char *buf);
extern char *ctime(const time_t *t);
extern char *ctime_r(const time_t *t, char *buf);

/* `struct timespec` has no member functions, so a C++ caller including only
 * this header would not get them; the include above is enough. */
#ifdef __cplusplus
}
#endif

#endif /* TIME_H */
