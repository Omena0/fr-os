/*
 * create.c - the life of a thread, from pthread_create() to pthread_join().
 *
 * All that a thread has is in one piece of memory: a page that cannot be used, so that a stack
 * which is too small ends the program and does not damage something else, the stack, the
 * thread-local variables, and its struct thread. Who joins it gives that back, or the thread
 * itself if it is detached.
 */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "thread.h"

#define PAGE 4096u

extern void sys_exit(int status) __attribute__((noreturn));
extern void __unmap_and_exit(void *memory, size_t size) __attribute__((noreturn));
_Static_assert(SYS_exit == 2 && SYS_munmap == 33, "cancel_point.S has these numbers");

__thread struct thread *__this_thread;
static struct thread first;
static volatile uint32_t live = 1;      /* threads that have not ended */

/* The first thread gets its struct thread when somebody needs it. */
struct thread *__thread_first(void)
{
    first.tid = (uint32_t)gettid();
    first.robust.list.next = &first.robust.list;
    __this_thread = &first;
    return &first;
}

/* ------------------------------------------------------------------ the end ----- */

static __attribute__((noreturn)) void end(struct thread *t)
{
    const sigset_t all = ~(sigset_t)0;

    t->cancel_disabled = true;
    while (t->cleanup) {
        struct __thread_cleanup *c = t->cleanup;

        t->cleanup = c->next;
        c->function(c->argument);
    }
    __thread_keys_destroy(t);
    __malloc_thread_end();

    /* Nothing of the program may run on a stack that is about to go. */
    __syscall3(SYS_rt_sigprocmask, SIG_BLOCK, (long)&all, 0);
    __mutex_release_robust(t);
    if (!__atomic_sub_fetch(&live, 1, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&live, 1, __ATOMIC_RELAXED);
        exit(0);                /* the process ends with its last thread */
    }
    __lock_take(&t->alive);
    t->ended = true;
    __lock_drop(&t->alive);

    if (t->robust_known)
        __syscall2(SYS_set_robust_list, 0, sizeof(struct robust_list_head));
    if (__atomic_exchange_n(&t->state, THREAD_ENDING, __ATOMIC_ACQ_REL) == THREAD_DETACHED &&
        t->memory) {
        __syscall1(SYS_set_tid_address, 0);
        __unmap_and_exit(t->memory, t->memory_size);
    }
    if (!t->memory)
        __syscall1(SYS_set_tid_address, (long)&t->tid);
    sys_exit(0);
}

void pthread_exit(void *result)
{
    struct thread *t = this_thread();

    t->result = result;
    end(t);
}

void __cancel(void)
{
    pthread_exit(PTHREAD_CANCELED);
}

static __attribute__((noreturn)) void run(void *argument)
{
    struct thread *t = argument;

    pthread_exit(t->start(t->argument));
}

/* ---------------------------------------------------------------- the start ----- */

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *argument)
{
    pthread_attr_t a;
    size_t below, above, size;
    char *memory, *tls, *pointer;
    struct thread *t;
    long rc;

    pthread_attr_init(&a);
    if (attr)
        a = *attr;
    if (!thread || !start_routine || a.stack_size < PTHREAD_STACK_MIN)
        return EINVAL;

    /* A stack of the program stays where it is, and has no guard. */
    below = a.stack ? 0 : a.guard_size + a.stack_size;
    above = __tls_size() + _Alignof(struct thread) + sizeof(struct thread);
    if (a.guard_size > SIZE_MAX / 4 || a.stack_size > SIZE_MAX / 4)
        return EINVAL;
    below = (below + PAGE - 1) & -(size_t)PAGE;
    size = (below + above + PAGE - 1) & -(size_t)PAGE;
    memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
        return EAGAIN;
    if (!a.stack && a.guard_size && mprotect(memory, a.guard_size, PROT_NONE) < 0) {
        munmap(memory, size);
        return EAGAIN;
    }

    tls = memory + below;
    pointer = __tls_place(tls);
    t = (struct thread *)((uintptr_t)(tls + __tls_size() + _Alignof(struct thread) - 1) &
                          -_Alignof(struct thread));
    t->state = a.detached ? THREAD_DETACHED : THREAD_JOINABLE;
    t->start = start_routine;
    t->argument = argument;
    t->memory = memory;
    t->memory_size = size;
    t->stack = a.stack ? a.stack : memory + a.guard_size;
    t->stack_size = a.stack ? a.stack_size : below - a.guard_size;
    t->guard_size = a.stack ? 0 : a.guard_size;
    t->robust.list.next = &t->robust.list;
    /* Its __this_thread is as far from its thread pointer as that of this thread is. */
    *(struct thread **)(pointer + ((char *)&__this_thread -
                                   (char *)__builtin_thread_pointer())) = t;

    this_thread();
    __threads_exist = true;
    __atomic_add_fetch(&live, 1, __ATOMIC_ACQ_REL);
    /* A detached thread can be gone when this returns, so `*thread` comes before. */
    *thread = (pthread_t)t;
    rc = __syscall6(SYS_thread_create, (long)run, (long)t,
                    (long)((char *)t->stack + t->stack_size), (long)pointer, (long)&t->tid,
                    (long)&t->tid);
    if (rc < 0) {
        __atomic_sub_fetch(&live, 1, __ATOMIC_ACQ_REL);
        munmap(memory, size);
        return rc == -ENOMEM ? EAGAIN : (int)-rc;
    }
    return 0;
}

/* The child has only the thread that called fork(), with an id of its own. */
void __thread_fork_child(void)
{
    struct thread *t = __this_thread;

    __threads_exist = false;
    live = 1;
    if (!t)
        return;
    t->tid = (uint32_t)gettid();
    t->robust_known = false;
    t->robust.list.next = &t->robust.list;
    t->robust.list_op_pending = NULL;
}

/* ------------------------------------------------------------------ joining ----- */

static void release(struct thread *t, void **result)
{
    if (result)
        *result = t->result;
    if (t->memory)
        munmap(t->memory, t->memory_size);
}

static int join(pthread_t thread, void **result, const struct timespec *until)
{
    struct thread *t = (struct thread *)thread;
    uint32_t tid;

    if (!t || __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == THREAD_DETACHED)
        return EINVAL;
    if (t == this_thread())
        return EDEADLK;
    if (until && !is_time(until))
        return EINVAL;
    while ((tid = __atomic_load_n(&t->tid, __ATOMIC_ACQUIRE)) != 0) {
        int err = __futex_wait_cancel(&t->tid, tid, CLOCK_REALTIME, until);

        if (err == ECANCELED)
            __cancel();
        if (err == ETIMEDOUT)
            return err;
    }
    release(t, result);
    return 0;
}

int pthread_join(pthread_t thread, void **result)
{
    return join(thread, result, NULL);
}

int pthread_timedjoin_np(pthread_t thread, void **result, const struct timespec *until)
{
    return join(thread, result, until);
}

int pthread_tryjoin_np(pthread_t thread, void **result)
{
    struct thread *t = (struct thread *)thread;

    if (t && __atomic_load_n(&t->tid, __ATOMIC_ACQUIRE))
        return EBUSY;
    return join(thread, result, NULL);
}

int pthread_detach(pthread_t thread)
{
    struct thread *t = (struct thread *)thread;
    uint32_t state = THREAD_JOINABLE;

    if (!t)
        return ESRCH;
    if (__atomic_compare_exchange_n(&t->state, &state, THREAD_DETACHED, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE))
        return 0;
    if (state == THREAD_DETACHED)
        return EINVAL;
    /* It is on its way out, and has left its memory to somebody else. */
    while ((state = __atomic_load_n(&t->tid, __ATOMIC_ACQUIRE)) != 0)
        __futex_wait(&t->tid, state, CLOCK_MONOTONIC, NULL);
    release(t, NULL);
    return 0;
}

/* -------------------------------------------------------------- about threads ----- */

pthread_t pthread_self(void)
{
    return (pthread_t)this_thread();
}

int pthread_equal(pthread_t left, pthread_t right)
{
    return left == right;
}

int pthread_yield(void)
{
    return sched_yield();
}

int pthread_kill(pthread_t thread, int sig)
{
    struct thread *t = (struct thread *)thread;
    const sigset_t all = ~(sigset_t)0;
    sigset_t old;
    int err = 0;

    if (sig < 0 || sig >= NSIG)
        return EINVAL;
    /* A handler that calls this again would wait for itself. */
    __syscall3(SYS_rt_sigprocmask, SIG_BLOCK, (long)&all, (long)&old);
    __lock_take(&t->alive);
    if (!t->ended)
        err = (int)-__syscall2(SYS_tkill, (long)t->tid, sig);
    __lock_drop(&t->alive);
    __syscall3(SYS_rt_sigprocmask, SIG_SETMASK, (long)&old, 0);
    return err;
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *old)
{
    int saved = errno, err = sigprocmask(how, set, old) < 0 ? errno : 0;

    errno = saved;
    return err;
}
