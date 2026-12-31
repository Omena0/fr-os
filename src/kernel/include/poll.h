/*
 * poll.h - what files are ready for, and waiting until they are.
 */
#ifndef POLL_H
#define POLL_H

#include <types.h>
#include <process.h>
#include <waitqueue.h>
#include <uapi/syscall.h>

/* What a file reports when a read, or a write, would not wait. */
#define POLL_READABLE (POLLIN | POLLRDNORM)
#define POLL_WRITABLE (POLLOUT | POLLWRNORM)

/* Reported whether or not they were asked for. */
#define POLL_ALWAYS   (POLLERR | POLLHUP)

/* What to do with the queue that a file names when it is asked what it is ready
 * for. The caller of file_poll() puts itself on it. */
struct poll_table {
    void (*add)(struct poll_table *table, struct wait_queue *q);
};

/* For ops->poll, before it looks at the state. At most one queue for each file. The
 * queue has to exist for as long as the file is open. */
static inline void poll_wait(struct poll_table *table, struct wait_queue *q)
{
    if (table)
        table->add(table, q);
}

/* Everything the file is ready for. `table` may be NULL. */
u32 file_poll(struct file *f, struct poll_table *table);

/* Drop a file that is about to be released from the epoll instances that watch it.
 * Called by file_put() if there are any. */
void epoll_forget_file(struct file *f);

/* Read an optional timeout in the form of a struct timespec. */
long poll_deadline_from_user(u64 utimespec, u64 *deadline);

/* The same from poll's milliseconds, where a negative number is forever. */
u64 poll_deadline_from_ms(s32 ms);

#endif /* POLL_H */
