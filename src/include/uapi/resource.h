/*
 * uapi/resource.h - what getrusage(2) and wait4(2) tell about the use of resources.
 *
 * The layout is that of Linux. What nobody counts here is 0.
 */
#ifndef UAPI_RESOURCE_H
#define UAPI_RESOURCE_H

#include <stdint.h>
#include <uapi/syscall.h>

#define RUSAGE_SELF       0     /* the process, also the threads that have ended */
#define RUSAGE_CHILDREN (-1)    /* those that were waited for, and theirs */
#define RUSAGE_THREAD     1

struct rusage {
    struct timeval ru_utime;    /* in the program */
    struct timeval ru_stime;    /* in the kernel */
    int64_t ru_maxrss;          /* the most memory at a time, in KiB. Of children, the largest */
    int64_t ru_ixrss, ru_idrss, ru_isrss;   /* nor on Linux */
    int64_t ru_minflt;          /* page faults */
    int64_t ru_majflt;          /* not told apart from the others */
    int64_t ru_nswap;
    int64_t ru_inblock, ru_oublock;         /* not counted */
    int64_t ru_msgsnd, ru_msgrcv, ru_nsignals;
    int64_t ru_nvcsw;           /* times it gave up the CPU to wait */
    int64_t ru_nivcsw;          /* times it had to let others run */
};

#endif /* UAPI_RESOURCE_H */
