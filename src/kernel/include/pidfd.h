/*
 * pidfd.h - a process behind a descriptor. Its id can be given to another process after it has
 * ended, and a descriptor cannot.
 */
#ifndef PIDFD_H
#define PIDFD_H

#include <types.h>

struct file;
struct task;

/* A new descriptor, in the current process, for the process whose main thread is `leader`.
 * `flags` can have O_NONBLOCK. It is closed by execve. */
long pidfd_create(struct task *leader, u32 flags);

/* The main thread behind a pidfd, or NULL if the file is something else. */
struct task *pidfd_task(const struct file *f);

#endif /* PIDFD_H */
