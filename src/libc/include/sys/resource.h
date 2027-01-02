/*
 * sys/resource.h - resource limits, and what was used.
 *
 * Limits are reported and validated, not enforced; see the kernel's
 * default_rlimit() for the values each resource reports.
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

/* `who` is RUSAGE_SELF, RUSAGE_CHILDREN or RUSAGE_THREAD. */
int getrusage(int who, struct rusage *usage);

#ifdef __cplusplus
}
#endif

#endif /* SYS_RESOURCE_H */
