/*
 * once.c - what happens once, and what each thread has for itself.
 */
#include <errno.h>
#include <limits.h>
#include <string.h>
#include "thread.h"

/* ------------------------------------------------------------------------ once ----- */

enum { NOT_YET, RUNNING, RUNNING_WAITERS, DONE };

static void once_set(pthread_once_t *once, uint32_t state)
{
    if (__atomic_exchange_n(once, state, __ATOMIC_ACQ_REL) == RUNNING_WAITERS)
        __futex_wake(once, INT_MAX);
}

/* The thread was cancelled, so somebody else has to do it. */
static void once_undo(void *once)
{
    once_set(once, NOT_YET);
}

int pthread_once(pthread_once_t *once, void (*routine)(void))
{
    for (;;) {
        uint32_t state = __atomic_load_n(once, __ATOMIC_ACQUIRE);

        if (state == DONE)
            return 0;
        if (state == NOT_YET) {
            if (!__atomic_compare_exchange_n(once, &state, RUNNING, false, __ATOMIC_ACQUIRE,
                                             __ATOMIC_ACQUIRE))
                continue;
            pthread_cleanup_push(once_undo, (void *)once);
            routine();
            pthread_cleanup_pop(0);
            once_set(once, DONE);
            return 0;
        }
        if (state == RUNNING &&
            !__atomic_compare_exchange_n(once, &state, RUNNING_WAITERS, false, __ATOMIC_ACQUIRE,
                                         __ATOMIC_ACQUIRE))
            continue;
        __futex_wait(once, RUNNING_WAITERS, CLOCK_MONOTONIC, NULL);
    }
}

/* ------------------------------------------------------------- values by a key ----- */

typedef void (*destructor)(void *);

static void no_destructor(void *value)
{
    (void)value;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static destructor destructors[PTHREAD_KEYS_MAX];    /* NULL for a key that is not used */
/* A new key with the number of an old one must not find its values. Each use of a number has
 * a serial number, and each value the one that it is for. */
static uint32_t serials[PTHREAD_KEYS_MAX];

int pthread_key_create(pthread_key_t *key, void (*function)(void *))
{
    int err = EAGAIN;

    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < PTHREAD_KEYS_MAX && err; i++) {
        if (destructors[i])
            continue;
        destructors[i] = function ? function : no_destructor;
        serials[i]++;
        *key = i;
        err = 0;
    }
    pthread_mutex_unlock(&lock);
    return err;
}

int pthread_key_delete(pthread_key_t key)
{
    int err = EINVAL;

    pthread_mutex_lock(&lock);
    if (key < PTHREAD_KEYS_MAX && destructors[key]) {
        destructors[key] = NULL;
        err = 0;
    }
    pthread_mutex_unlock(&lock);
    return err;
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    struct thread *t = this_thread();

    if (key >= PTHREAD_KEYS_MAX || !destructors[key])
        return EINVAL;
    t->values[key] = (void *)value;
    t->value_serials[key] = serials[key];
    t->has_values = true;
    return 0;
}

void *pthread_getspecific(pthread_key_t key)
{
    struct thread *t = this_thread();

    if (key >= PTHREAD_KEYS_MAX || t->value_serials[key] != serials[key])
        return NULL;
    return t->values[key];
}

/* A destructor can set values again, which is why there are several rounds. */
void __thread_keys_destroy(struct thread *t)
{
    for (int round = 0; t->has_values && round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
        t->has_values = false;
        for (pthread_key_t key = 0; key < PTHREAD_KEYS_MAX; key++) {
            void *value = pthread_getspecific(key);
            destructor function;

            pthread_mutex_lock(&lock);
            function = destructors[key];
            pthread_mutex_unlock(&lock);
            t->values[key] = NULL;
            if (value && function)
                function(value);
        }
    }
}
