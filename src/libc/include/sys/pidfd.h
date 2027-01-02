/*
 * sys/pidfd.h - descriptors for processes.
 *
 * poll() says that one can be read when the process has ended, and waitid() takes one with
 * P_PIDFD. execve() closes them.
 */
#ifndef SYS_PIDFD_H
#define SYS_PIDFD_H

#include <signal.h>
#include <sys/types.h>
#include <uapi/syscall.h>       /* PIDFD_NONBLOCK */

#ifdef __cplusplus
extern "C" {
#endif

/* `flags` are PIDFD_NONBLOCK or 0 for the first, and 0 for the others. */
int pidfd_open(pid_t pid, unsigned int flags);
int pidfd_send_signal(int pidfd, int sig, siginfo_t *info, unsigned int flags);
/* The same file as the descriptor `fd` of the process. */
int pidfd_getfd(int pidfd, int fd, unsigned int flags);

#ifdef __cplusplus
}
#endif

#endif /* SYS_PIDFD_H */
