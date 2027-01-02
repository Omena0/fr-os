/* thread_impl.h - thread-local storage, for the start of the program and of each thread. */
#ifndef THREAD_IMPL_H
#define THREAD_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* How much memory a thread needs for it, and the thread pointer in such memory, which it fills
 * in. The memory has to be zero. */
size_t __tls_size(void);
void *__tls_place(void *memory);

/* For the first thread, before anything else can run. */
void __tls_start(void);

/*
 * A lock that the thread which has it can take again. All zero is one that nobody has. While
 * there is only one thread it costs next to nothing.
 */
struct lock {
    volatile uint32_t state;    /* 0, 1, or 2 if somebody may wait for it */
    const void *owner;          /* an address that only this thread has */
    unsigned depth;
};

extern bool __threads_exist;    /* or have existed */

bool __lock_try(struct lock *lock);
void __lock_take(struct lock *lock);
void __lock_drop(struct lock *lock);

static inline void __lock_drop_at_end(struct lock **lock)
{
    if (*lock)
        __lock_drop(*lock);
}

static inline struct lock *__lock_take_if_needed(struct lock *lock)
{
    if (!__threads_exist)
        return NULL;
    __lock_take(lock);
    return lock;
}

/* Until the end of the block. */
#define WITH_LOCK(which)                                                            \
    struct lock *held_ __attribute__((cleanup(__lock_drop_at_end), unused)) =       \
        __lock_take_if_needed(which)

#endif /* THREAD_IMPL_H */
