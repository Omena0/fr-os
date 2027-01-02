/*
 * thread.h - what the files about threads share.
 */
#ifndef LIBC_THREAD_H
#define LIBC_THREAD_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/syscall.h>
#include "../thread_impl.h"

enum thread_state { THREAD_JOINABLE, THREAD_DETACHED, THREAD_ENDING };

/* A thread. It is at the end of the memory that has its stack, and pthread_t points to it. */
struct thread {
    volatile uint32_t tid;      /* the kernel makes it 0 when the thread is gone */
    volatile uint32_t state;
    void *(*start)(void *);
    void *argument, *result;

    void *memory;               /* to unmap at the end; NULL for the first thread */
    size_t memory_size;
    void *stack;
    size_t stack_size, guard_size;

    struct lock alive;          /* held while somebody sends a signal */
    bool ended;                 /* too late for one */

    /* See cancel.c. */
    volatile uint32_t cancelled;
    volatile bool cancel_disabled, cancel_anywhere;
    struct __thread_cleanup *cleanup;

    struct robust_list_head robust;
    bool robust_known;          /* to the kernel */

    bool has_values;
    void *values[PTHREAD_KEYS_MAX];
    uint32_t value_serials[PTHREAD_KEYS_MAX];   /* see once.c */
};

extern __thread struct thread *__this_thread;
struct thread *__thread_first(void);

static inline struct thread *this_thread(void)
{
    struct thread *t = __this_thread;

    return t ? t : __thread_first();
}

/* The end of the calling thread, from whatever it was doing. */
void __thread_keys_destroy(struct thread *t);
void __mutex_release_robust(struct thread *t);

/* The calling thread has been cancelled: does not return. */
void __cancel(void) __attribute__((noreturn));
/* Whether that should happen now. */
bool __cancel_due(const struct thread *t);

extern long __syscall1(long number, long a);
extern long __syscall2(long number, long a, long b);
extern long __syscall3(long number, long a, long b, long c);
extern long __syscall4(long number, long a, long b, long c, long d);
extern long __syscall6(long number, long a, long b, long c, long d, long e, long f);

/* sigprocmask() with the signals of the library too, which that leaves alone. */
static inline void signal_mask(int how, const sigset_t *set, sigset_t *old)
{
    __syscall4(SYS_rt_sigprocmask, how, (long)set, (long)old, sizeof(*set));
}

/* ------------------------------------------------------------------ waiting ----- */

/* Sleep while the word is `expected`, until the time `until` of `clock` unless that is NULL.
 * 0 or an error number, and 0 does not say that anything has changed. */
int __futex_wait(volatile uint32_t *word, uint32_t expected, clockid_t clock,
                 const struct timespec *until);
/* The same as a point where the thread can be cancelled. Then it returns THREAD_CANCELLED,
 * and the caller calls __cancel() when everything is in order. */
int __futex_wait_cancel(volatile uint32_t *word, uint32_t expected, clockid_t clock,
                        const struct timespec *until);
void __futex_wake(volatile uint32_t *word, int count);

static inline bool is_time(const struct timespec *ts)
{
    return ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000;
}

static inline bool is_wait_clock(clockid_t clock)
{
    return clock == CLOCK_REALTIME || clock == CLOCK_MONOTONIC;
}

#endif /* LIBC_THREAD_H */
