/* sys/times.h - the CPU time of the process and of its children. */
#ifndef SYS_TIMES_H
#define SYS_TIMES_H

#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* All in ticks, of which sysconf(_SC_CLK_TCK) are a second. */
struct tms {
    clock_t tms_utime;      /* in the program */
    clock_t tms_stime;      /* in the kernel */
    clock_t tms_cutime;     /* the same for the children that were waited for */
    clock_t tms_cstime;
};

/* Returns the time since some moment in the past. */
clock_t times(struct tms *buf);

#ifdef __cplusplus
}
#endif

#endif /* SYS_TIMES_H */
