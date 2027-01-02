/*
 * sys/resource.h - resource limits, and what was used.
 *
 * RLIMIT_RSS, RLIMIT_CORE and RLIMIT_LOCKS change nothing, and those for the scheduler and for
 * message queues wait for these.
 */
#ifndef SYS_RESOURCE_H
#define SYS_RESOURCE_H

#include <sys/types.h>
#include <uapi/resource.h>
#include <uapi/sysinfo.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t rlim_t;

int getrlimit(int resource, struct rlimit *rlim);
int setrlimit(int resource, const struct rlimit *rlim);
/* Both at once, and for any process of this user. `new` and `old` can be NULL. */
int prlimit(pid_t pid, int resource, const struct rlimit *new_limit, struct rlimit *old_limit);

/* `who` is RUSAGE_SELF, RUSAGE_CHILDREN or RUSAGE_THREAD. */
int getrusage(int who, struct rusage *usage);

#ifdef __cplusplus
}
#endif

#endif /* SYS_RESOURCE_H */
