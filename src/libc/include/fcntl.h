/*
 * fcntl.h — file control.
 *
 * The flags and commands are in uapi/syscall.h. F_SETFL only changes O_NONBLOCK and
 * O_APPEND.
 */
#ifndef FCNTL_H
#define FCNTL_H

#include <sys/types.h>
#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

int fcntl(int fd, int cmd, ...);

/* Reserve, zero or give back storage of a file; `mode` is made of FALLOC_FL_*. */
int fallocate(int fd, int mode, off_t offset, off_t length);
/* Reserve storage. Returns 0 or an error number, and does not set errno. */
int posix_fallocate(int fd, off_t offset, off_t length);

#ifdef __cplusplus
}
#endif

#endif /* FCNTL_H */
