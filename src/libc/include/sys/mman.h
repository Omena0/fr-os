/*
 * sys/mman.h - memory mapping: memory of the process, shared memory and files.
 */
#ifndef SYS_MMAN_H
#define SYS_MMAN_H

#include <sys/types.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/mman.h>
#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAP_FAILED ((void *)-1)

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t length);
int mprotect(void *addr, size_t len, int prot);

/* With MREMAP_FIXED, the new address is one more argument. */
void *mremap(void *addr, size_t old_len, size_t new_len, int flags, ...);
int madvise(void *addr, size_t len, int advice);

/* Get what was written to a MAP_SHARED mapping into the file, and to the disk with
 * MS_SYNC. Who reads the file or has it mapped sees it at once. */
int msync(void *addr, size_t len, int flags);

/* Memory of a process always stays in memory, so these only check the range. */
int mlock(const void *addr, size_t len);
int munlock(const void *addr, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* SYS_MMAN_H */
