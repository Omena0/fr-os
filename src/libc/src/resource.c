/*
 * resource.c - resource limits, and what was used.
 */
#include <sys/resource.h>
#include <sys/times.h>
#include <unistd.h>

extern int sys_getrlimit(int resource, struct rlimit *rlim);
extern int sys_setrlimit(int resource, const struct rlimit *rlim);
extern int sys_prlimit(pid_t pid, int resource, const struct rlimit *new, struct rlimit *old);
extern int sys_getrusage(int who, struct rusage *usage);

int getrlimit(int resource, struct rlimit *rlim)
{
    return sys_getrlimit(resource, rlim);
}

int setrlimit(int resource, const struct rlimit *rlim)
{
    return sys_setrlimit(resource, rlim);
}

int prlimit(pid_t pid, int resource, const struct rlimit *new, struct rlimit *old)
{
    return sys_prlimit(pid, resource, new, old);
}

int getrusage(int who, struct rusage *usage)
{
    return sys_getrusage(who, usage);
}

static clock_t ticks_of(const struct timeval *tv)
{
    long hz = sysconf(_SC_CLK_TCK);

    return tv->tv_sec * hz + tv->tv_usec * hz / 1000000;
}

clock_t times(struct tms *buf)
{
    struct rusage own, children;
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0 || getrusage(RUSAGE_SELF, &own) < 0 ||
        getrusage(RUSAGE_CHILDREN, &children) < 0)
        return (clock_t)-1;
    if (buf)
        *buf = (struct tms){
            .tms_utime = ticks_of(&own.ru_utime), .tms_stime = ticks_of(&own.ru_stime),
            .tms_cutime = ticks_of(&children.ru_utime),
            .tms_cstime = ticks_of(&children.ru_stime),
        };
    return ticks_of(&(struct timeval){ now.tv_sec, now.tv_nsec / 1000 });
}
