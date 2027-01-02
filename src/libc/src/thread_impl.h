/* thread_impl.h - thread-local storage, for the start of the program and of each thread. */
#ifndef THREAD_IMPL_H
#define THREAD_IMPL_H

#include <stddef.h>

/* How much memory a thread needs for it, and the thread pointer in such memory, which it fills
 * in. The memory has to be zero. */
size_t __tls_size(void);
void *__tls_place(void *memory);

/* For the first thread, before anything else can run. */
void __tls_start(void);

#endif /* THREAD_IMPL_H */
