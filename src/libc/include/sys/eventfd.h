/*
 * sys/eventfd.h - a counter behind a descriptor (eventfd(2)).
 */
#ifndef SYS_EVENTFD_H
#define SYS_EVENTFD_H

#include <stdint.h>
#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t eventfd_t;

int eventfd(unsigned int initval, int flags);
int eventfd_read(int fd, eventfd_t *value);
int eventfd_write(int fd, eventfd_t value);

#ifdef __cplusplus
}
#endif

#endif /* SYS_EVENTFD_H */
