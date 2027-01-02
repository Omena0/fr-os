/*
 * sched.h - giving up the CPU, and new processes that share things with this one.
 */
#ifndef SCHED_H
#define SCHED_H

#include <sys/types.h>
#include <uapi/sched.h>          /* CLONE_* */

#ifdef __cplusplus
extern "C" {
#endif

int sched_yield(void);

/*
 * Run a function in a new process or thread, which ends with what it returns. `stack` is the end
 * of the memory for its stack. What the flags ask for follows, in this order:
 * pid_t *parent_tid, void *tls, pid_t *child_tid.
 */
int clone(int (*function)(void *), void *stack, int flags, void *argument, ...);

#ifdef __cplusplus
}
#endif

#endif /* SCHED_H */
