/*
 * sys/prctl.h - settings of a process (prctl(2)).
 */
#ifndef SYS_PRCTL_H
#define SYS_PRCTL_H

#include <uapi/prctl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Up to four more arguments, each as wide as a long. */
int prctl(int option, ...);

#ifdef __cplusplus
}
#endif

#endif /* SYS_PRCTL_H */
