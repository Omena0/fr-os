/*
 * errno.h — POSIX errno.
 *
 * errno is an alias for __errno, of which every thread has its own. The kernel returns
 * -errno, and the libc stores it here as a positive number.
 */
#ifndef ERRNO_H
#define ERRNO_H

#include <uapi/errno.h>

extern __thread int __errno;

#define errno (__errno)

/* argv[0], and what follows the last slash in it. */
extern char *program_invocation_name;
extern char *program_invocation_short_name;

#endif /* ERRNO_H */