/*
 * sched.h - giving up the CPU.
 */
#ifndef SCHED_H
#define SCHED_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

int sched_yield(void);

#ifdef __cplusplus
}
#endif

#endif /* SCHED_H */
