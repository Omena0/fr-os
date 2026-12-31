/*
 * sys/signalfd.h - signals behind a descriptor (signalfd(2)).
 */
#ifndef SYS_SIGNALFD_H
#define SYS_SIGNALFD_H

#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A new descriptor if `fd` is -1, or a new mask for that one. */
int signalfd(int fd, const sigset_t *mask, int flags);

#ifdef __cplusplus
}
#endif

#endif /* SYS_SIGNALFD_H */
