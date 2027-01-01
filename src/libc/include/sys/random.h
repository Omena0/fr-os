/* sys/random.h - random numbers that nobody can guess. rand() is for games. */
#ifndef SYS_RANDOM_H
#define SYS_RANDOM_H

#include <sys/types.h>
#include <uapi/syscall.h>       /* GRND_* */

/* Returns how many bytes there are, which is less than `size` only after a signal and for more
 * than 256 of them. */
ssize_t getrandom(void *buf, size_t size, unsigned flags);
int getentropy(void *buf, size_t size);     /* at most 256 bytes, and then always all */

#endif /* SYS_RANDOM_H */
