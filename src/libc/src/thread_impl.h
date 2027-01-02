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
extern __thread unsigned __locks_held;  /* by this thread, which cannot be cancelled then */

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

/*
 * A system call that can wait for long, and in which a thread can be cancelled
 * (pthread_cancel). The raw one returns -THREAD_CANCELLED for that, and the other does not
 * return. They are in thread/cancel.c.
 */
/* More than any error number, as system calls can also fail with ECANCELED. */
#define THREAD_CANCELLED 4096
long __syscall_point(long number, long a, long b, long c, long d, long e, long f);
long __syscall_point_raw(long number, long a, long b, long c, long d, long e, long f);

/* The library has the first two real-time signals for itself. SIGRTMIN comes after them, and
 * programs cannot block them or handle them. */
#define SIGNAL_CANCEL 32
#define SIGNAL_TIMER  33        /* thread/timer.c */
#define SIGNALS_OWN (3ULL << (SIGNAL_CANCEL - 1))

struct sigaction;
int __sigaction_any(int sig, const struct sigaction *act);

/* For the heap (malloc.c): this thread ends, and around fork(). */
void __malloc_thread_end(void);
void __malloc_fork_begin(void);
void __malloc_fork_end(void);

/* After fork(), in the child. */
void __thread_fork_child(void);
void __atfork_run(int when);    /* 0 before, 1 in the parent, 2 in the child */

#endif /* THREAD_IMPL_H */
