/*
 * sys/sendfile.h - copying from a file to any descriptor inside the kernel.
 */
#ifndef SYS_SENDFILE_H
#define SYS_SENDFILE_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copy up to `count` bytes. With `offset`, reading starts there, the position of `in`
 * does not change, and *offset is where the copy ended. Returns the bytes copied. */
ssize_t sendfile(int out, int in, off_t *offset, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* SYS_SENDFILE_H */
