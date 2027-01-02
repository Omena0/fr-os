/*
 * timer.c - timers that start a thread (SIGEV_THREAD of timer_create).
 *
 * The kernel can only send a signal. It goes to one thread of the library, which waits for
 * nothing else, and starts a thread of the program for each.
 */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include "thread.h"

extern int sys_timer_create(clockid_t clock, struct sigevent *event, int *id);

struct thread_timer {
    struct thread_timer *next;
    timer_t id;
    uintptr_t serial;           /* an expiry can arrive when its timer is gone already, and
                                 * another one has the id */
    void (*function)(union sigval);
    union sigval value;
    pthread_attr_t attr;
};

/* What a new thread has to do. The timer can be deleted before it gets to that. */
struct expiry {
    void (*function)(union sigval);
    union sigval value;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;    /* guards all of these */
static struct thread_timer *timers;
static uintptr_t last_serial;
static uint32_t waiting_tid;    /* of the thread that waits, or 0 */
static bool knows_fork;

static const sigset_t timer_signal = 1ULL << (SIGNAL_TIMER - 1);

static void *run(void *argument)
{
    const sigset_t cancel = 1ULL << (SIGNAL_CANCEL - 1);
    struct expiry e = *(struct expiry *)argument;

    free(argument);
    signal_mask(SIG_UNBLOCK, &cancel, NULL);
    e.function(e.value);
    return NULL;
}

/* Without memory for the thread there is nobody to tell, and the expiry is lost. */
static void expired(uintptr_t serial)
{
    struct expiry *e = malloc(sizeof(*e));
    struct thread_timer *t;
    pthread_attr_t attr;
    pthread_t thread;

    if (!e)
        return;
    pthread_mutex_lock(&lock);
    for (t = timers; t && t->serial != serial; t = t->next)
        ;
    if (t) {
        *e = (struct expiry){ t->function, t->value };
        attr = t->attr;
    }
    pthread_mutex_unlock(&lock);
    if (!t || pthread_create(&thread, &attr, run, e) != 0)
        free(e);
}

static void *wait_for_timers(void *argument)
{
    (void)argument;
    for (;;) {
        siginfo_t info;

        if (__syscall6(SYS_rt_sigtimedwait, (long)&timer_signal, (long)&info, 0,
                       sizeof(sigset_t), 0, 0) == SIGNAL_TIMER && info.si_code == SI_TIMER)
            expired((uintptr_t)info.si_value.sival_ptr);
    }
    return NULL;
}

/* A child has neither the timers nor the thread. */
static void before_fork(void)
{
    pthread_mutex_lock(&lock);
}

static void after_fork(void)
{
    pthread_mutex_unlock(&lock);
}

static void after_fork_child(void)
{
    lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    waiting_tid = 0;
    while (timers) {
        struct thread_timer *t = timers;

        timers = t->next;
        free(t);
    }
}

/* Start the thread that waits, if there is none. It and those that it starts block all
 * signals, so that handlers run where the program expects them. */
static int start_locked(void)
{
    const sigset_t all = ~(sigset_t)0;
    sigset_t old;
    pthread_attr_t attr;
    pthread_t thread;
    int err;

    if (waiting_tid)
        return 0;
    if (!knows_fork && pthread_atfork(before_fork, after_fork, after_fork_child) != 0)
        return ENOMEM;
    knows_fork = true;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    signal_mask(SIG_BLOCK, &all, &old);
    err = pthread_create(&thread, &attr, wait_for_timers, NULL);
    signal_mask(SIG_SETMASK, &old, NULL);
    /* It never ends, so the structure stays. */
    if (!err)
        waiting_tid = ((struct thread *)thread)->tid;
    return err;
}

int __timer_create_thread(clockid_t clock, const struct sigevent *event, timer_t *timer)
{
    struct thread_timer *t = malloc(sizeof(*t));
    struct sigevent signal = { .sigev_notify = SIGEV_THREAD_ID, .sigev_signo = SIGNAL_TIMER };
    int err;

    if (!t) {
        errno = EAGAIN;
        return -1;
    }
    t->function = event->sigev_notify_function;
    t->value = event->sigev_value;
    pthread_attr_init(&t->attr);
    if (event->sigev_notify_attributes)
        t->attr = *(const pthread_attr_t *)event->sigev_notify_attributes;
    pthread_attr_setdetachstate(&t->attr, PTHREAD_CREATE_DETACHED);

    pthread_mutex_lock(&lock);
    err = start_locked();
    if (!err) {
        t->serial = ++last_serial;
        signal.sigev_value.sival_ptr = (void *)t->serial;
        signal.sigev_notify_thread_id = (int)waiting_tid;
        err = sys_timer_create(clock, &signal, &t->id) < 0 ? errno : 0;
    }
    if (!err) {
        *timer = t->id;
        t->next = timers;
        timers = t;
    }
    pthread_mutex_unlock(&lock);
    if (!err)
        return 0;
    free(t);
    errno = err;
    return -1;
}

void __timer_forget(timer_t timer)
{
    struct thread_timer **at, *t;

    if (!__atomic_load_n(&timers, __ATOMIC_RELAXED))
        return;
    pthread_mutex_lock(&lock);
    for (at = &timers; *at && (*at)->id != timer; at = &(*at)->next)
        ;
    t = *at;
    if (t)
        *at = t->next;
    pthread_mutex_unlock(&lock);
    free(t);
}
