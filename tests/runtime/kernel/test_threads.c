/*
 * test_threads.c - threads of the C library: how they end, and what they wait with.
 */
#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <threads.h>
#include <unistd.h>

#define MANY 8
#define EQ(got, want, what) TEST_ASSERT_EQ((long)(got), (long)(want), what)

static void nap(long ms)
{
    nanosleep(&(struct timespec){ ms / 1000, ms % 1000 * 1000000 }, NULL);
}

static struct timespec in_ms(clockid_t clock, long ms)
{
    struct timespec ts;

    clock_gettime(clock, &ts);
    ts.tv_nsec += ms * 1000000;
    ts.tv_sec += ts.tv_nsec / 1000000000;
    ts.tv_nsec %= 1000000000;
    return ts;
}

/* How many threads the process has, and how much memory. */
static long status_of(const char *field)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[128];
    long value = -1;

    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, field, strlen(field)))
            value = atol(line + strlen(field));
    if (f)
        fclose(f);
    return value;
}

static bool wait_for_threads(long n)
{
    for (int i = 0; i < 200 && status_of("Threads:") != n; i++)
        nap(10);
    return status_of("Threads:") == n;
}

/* -------------------------------------------------------------------- the end ----- */

static void *return_argument(void *argument)
{
    return argument;
}

static sem_t go;

static void *wait_to_go(void *argument)
{
    sem_wait(&go);
    return argument;
}

static int test_join(void)
{
    pthread_t thread;
    void *result;
    struct timespec soon;

    EQ(pthread_create(&thread, NULL, return_argument, (void *)5), 0, "create");
    EQ(pthread_join(thread, &result), 0, "join");
    EQ(result, 5, "what it returned");
    EQ(pthread_join(pthread_self(), NULL), EDEADLK, "itself");

    sem_init(&go, 0, 0);
    EQ(pthread_create(&thread, NULL, wait_to_go, (void *)6), 0, "create");
    EQ(pthread_tryjoin_np(thread, &result), EBUSY, "it still runs");
    soon = in_ms(CLOCK_REALTIME, 30);
    EQ(pthread_timedjoin_np(thread, &result, &soon), ETIMEDOUT, "for too long");
    sem_post(&go);
    EQ(pthread_join(thread, &result), 0, "now it ends");
    EQ(result, 6, "what it returned");
    EQ(waitpid(-1, NULL, WNOHANG), -1, "threads are no children");
    EQ(errno, ECHILD, "of their process");
    TEST_ASSERT(wait_for_threads(1), "nothing is left of them");
    return TEST_PASS;
}

static int test_detach(void)
{
    pthread_attr_t attr;
    pthread_t thread;
    long before;

    pthread_attr_init(&attr);
    EQ(pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED), 0, "detached");
    TEST_ASSERT(wait_for_threads(1), "one thread");
    before = status_of("VmSize:");
    for (int i = 0; i < 100; i++) {
        EQ(pthread_create(&thread, i % 2 ? &attr : NULL, return_argument, NULL), 0, "create");
        if (i % 2 == 0)
            EQ(pthread_detach(thread), 0, "detach");
        if (i % 20 == 19)
            TEST_ASSERT(wait_for_threads(1), "they end");
    }
    TEST_ASSERT(wait_for_threads(1), "all of them");
    TEST_ASSERT(status_of("VmSize:") <= before + 1024, "and give their memory back");

    sem_init(&go, 0, 0);
    EQ(pthread_create(&thread, &attr, wait_to_go, NULL), 0, "create");
    EQ(pthread_join(thread, NULL), EINVAL, "a detached one cannot be joined");
    EQ(pthread_detach(thread), EINVAL, "or detached again");
    sem_post(&go);
    TEST_ASSERT(wait_for_threads(1), "the last one");
    return TEST_PASS;
}

static int test_attributes(void)
{
    static char own[65536] __attribute__((aligned(16)));
    pthread_attr_t attr, got;
    pthread_t thread;
    void *stack;
    size_t size;

    pthread_attr_init(&attr);
    EQ(pthread_attr_setstacksize(&attr, 100), EINVAL, "too small");
    EQ(pthread_attr_setstack(&attr, own, sizeof(own)), 0, "a stack of the program");
    sem_init(&go, 0, 0);
    EQ(pthread_create(&thread, &attr, wait_to_go, (void *)9), 0, "create");
    pthread_getattr_np(thread, &got);
    pthread_attr_getstack(&got, &stack, &size);
    TEST_ASSERT(stack == own && size == sizeof(own), "the thread has it");
    sem_post(&go);
    EQ(pthread_join(thread, &stack), 0, "join");
    EQ(stack, 9, "its result");
    EQ(pthread_getattr_np(pthread_self(), &got), 0, "the first thread");
    pthread_attr_getstack(&got, &stack, &size);
    TEST_ASSERT((char *)&attr >= (char *)stack && (char *)&attr < (char *)stack + size,
                "has its stack here");
    return TEST_PASS;
}

static void *use_much_stack(void *argument)
{
    volatile char block[4096];

    block[0] = (char)(uintptr_t)argument;
    return block[0] == 99 ? NULL : (char *)use_much_stack(argument) + block[0];
}

static void ended(void)
{
    write(1, "", 0);
    _exit(21);
}

static void *end_last(void *argument)
{
    (void)argument;
    nap(50);
    return NULL;
}

static int test_ends_process(void)
{
    pthread_t thread;
    int status;
    pid_t child = fork();

    if (!child) {
        atexit(ended);
        pthread_create(&thread, NULL, end_last, NULL);
        pthread_exit(NULL);
    }
    waitpid(child, &status, 0);
    TEST_ASSERT(WIFEXITED(status), "the last thread ends the process");
    EQ(WEXITSTATUS(status), 21, "with the functions of atexit()");

    child = fork();
    if (!child) {
        pthread_create(&thread, NULL, use_much_stack, NULL);
        pthread_join(thread, NULL);
        _exit(0);
    }
    waitpid(child, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "the guard of the stack");
    return TEST_PASS;
}

/* --------------------------------------------------------------- cancellation ----- */

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static volatile int cleaned, started;
static int pipe_ends[2];

static void clean(void *argument)
{
    cleaned = cleaned * 10 + (int)(intptr_t)argument;
}

static void clean_mutex(void *argument)
{
    /* A thread that is cancelled in pthread_cond_wait() has the mutex. */
    cleaned = pthread_mutex_unlock(argument) == 0 ? 7 : -1;
}

static void *cancel_read(void *argument)
{
    char c;

    pthread_cleanup_push(clean, (void *)1);
    pthread_cleanup_push(clean, (void *)2);
    started = 1;
    read(pipe_ends[0], &c, 1);
    pthread_cleanup_pop(0);
    pthread_cleanup_pop(0);
    return argument;
}

static void *cancel_cond(void *argument)
{
    pthread_mutex_lock(&mutex);
    pthread_cleanup_push(clean_mutex, &mutex);
    started = 1;
    for (;;)
        pthread_cond_wait(&cond, &mutex);
    pthread_cleanup_pop(0);
    return argument;
}

static void *cancel_sleep(void *argument)
{
    started = 1;
    nap(20000);
    return argument;
}

static void *cancel_poll(void *argument)
{
    started = 1;
    select(0, NULL, NULL, NULL, NULL);
    return argument;
}

static void *cancel_semaphore(void *argument)
{
    started = 1;
    sem_wait(&go);
    return argument;
}

static void *cancel_computing(void *argument)
{
    volatile unsigned long n __attribute__((unused)) = 0;

    pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, NULL);
    started = 1;
    for (;;)
        n++;
    return argument;
}

static void *cancel_before(void *argument)
{
    started = 1;
    while (cleaned != 3)
        sched_yield();
    pthread_testcancel();
    return argument;
}

static void *cancel_later(void *argument)
{
    int old;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    started = 1;
    nap(50);
    cleaned = 5;
    pthread_setcancelstate(old, NULL);
    nap(0);
    cleaned = 6;
    return argument;
}

static long cancel_one(void *(*function)(void *), long wait)
{
    pthread_t thread;
    void *result = NULL;

    cleaned = started = 0;
    pthread_create(&thread, NULL, function, NULL);
    while (!started)
        sched_yield();
    if (wait)
        nap(wait);
    pthread_cancel(thread);
    if (function == cancel_before)
        cleaned = 3;
    pthread_join(thread, &result);
    return (long)result;
}

static int test_cancel(void)
{
    int waiting;

    pipe(pipe_ends);
    /* Without a wait, the signal can come at any point of the way into the system call. */
    for (int i = 0; i < 20; i++) {
        EQ(cancel_one(cancel_read, i % 2 * 20), PTHREAD_CANCELED, "read");
        EQ(cleaned, 21, "the newest handler comes first");
    }
    EQ(cancel_one(cancel_cond, 20), PTHREAD_CANCELED, "pthread_cond_wait");
    EQ(cleaned, 7, "with the mutex");
    EQ(pthread_mutex_trylock(&mutex), 0, "which is free again");
    pthread_mutex_unlock(&mutex);
    EQ(cancel_one(cancel_sleep, 20), PTHREAD_CANCELED, "nanosleep");
    EQ(cancel_one(cancel_poll, 20), PTHREAD_CANCELED, "select");
    sem_init(&go, 0, 0);
    EQ(cancel_one(cancel_semaphore, 20), PTHREAD_CANCELED, "sem_wait");
    EQ(go.state, 0, "nobody waits any more");
    sem_post(&go);
    sem_getvalue(&go, &waiting);
    EQ(waiting, 1, "so this stays");
    EQ(cancel_one(cancel_computing, 20), PTHREAD_CANCELED, "anywhere");
    EQ(cancel_one(cancel_before, 0), PTHREAD_CANCELED, "pthread_testcancel");
    EQ(cancel_one(cancel_later, 0), PTHREAD_CANCELED, "later");
    EQ(cleaned, 5, "when it is allowed");
    close(pipe_ends[0]);
    close(pipe_ends[1]);
    return TEST_PASS;
}

/* --------------------------------------------------------------------- mutexes ----- */

static int counter;

static void *count_up(void *argument)
{
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(argument);
        int value = counter;

        if (i % 100 == 0)
            sched_yield();
        counter = value + 1;
        pthread_mutex_unlock(argument);
    }
    return NULL;
}

static pthread_mutex_t mutex_of(int type, int robust)
{
    pthread_mutexattr_t attr;
    pthread_mutex_t m;

    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutexattr_setrobust(&attr, robust);
    pthread_mutex_init(&m, &attr);
    return m;
}

static void *try_lock(void *argument)
{
    return (void *)(intptr_t)pthread_mutex_trylock(argument);
}

static void *unlock_other(void *argument)
{
    return (void *)(intptr_t)pthread_mutex_unlock(argument);
}

static long in_thread(void *(*function)(void *), void *argument)
{
    pthread_t thread;
    void *result;

    pthread_create(&thread, NULL, function, argument);
    pthread_join(thread, &result);
    return (long)result;
}

static int test_mutexes(void)
{
    pthread_t threads[MANY];
    pthread_mutex_t m;
    struct timespec soon;

    for (int kind = 0; kind < 6; kind++) {
        m = mutex_of(kind % 3, kind / 3);
        counter = 0;
        for (int i = 0; i < MANY; i++)
            pthread_create(&threads[i], NULL, count_up, &m);
        for (int i = 0; i < MANY; i++)
            pthread_join(threads[i], NULL);
        EQ(counter, MANY * 2000, "one at a time");
        EQ(m.word, 0, "and free in the end");
    }

    m = mutex_of(PTHREAD_MUTEX_RECURSIVE, 0);
    for (int i = 0; i < 3; i++)
        EQ(pthread_mutex_lock(&m), 0, "again and again");
    for (int i = 0; i < 3; i++) {
        EQ(in_thread(try_lock, &m), EBUSY, "not for others");
        EQ(pthread_mutex_unlock(&m), 0, "as often");
    }
    EQ(pthread_mutex_unlock(&m), EPERM, "not once more");

    m = mutex_of(PTHREAD_MUTEX_ERRORCHECK, 0);
    EQ(pthread_mutex_lock(&m), 0, "lock");
    EQ(pthread_mutex_lock(&m), EDEADLK, "twice is an error");
    EQ(in_thread(unlock_other, &m), EPERM, "another thread");
    EQ(pthread_mutex_destroy(&m), EBUSY, "in use");
    EQ(pthread_mutex_unlock(&m), 0, "unlock");
    EQ(pthread_mutex_destroy(&m), 0, "destroy");

    m = mutex_of(PTHREAD_MUTEX_NORMAL, 0);
    pthread_mutex_lock(&m);
    soon = in_ms(CLOCK_REALTIME, 30);
    EQ(pthread_mutex_timedlock(&m, &soon), ETIMEDOUT, "until a time");
    soon = in_ms(CLOCK_MONOTONIC, 30);
    EQ(pthread_mutex_clocklock(&m, CLOCK_MONOTONIC, &soon), ETIMEDOUT, "of the other clock");
    soon.tv_nsec = -1;
    EQ(pthread_mutex_timedlock(&m, &soon), EINVAL, "no time");
    pthread_mutex_unlock(&m);
    EQ(pthread_mutex_timedlock(&m, &soon), 0, "that does not matter if it is free");
    return TEST_PASS;
}

static void *lock_and_end(void *argument)
{
    return (void *)(intptr_t)pthread_mutex_lock(argument);
}

static int test_robust(void)
{
    pthread_mutex_t *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1,
                              0);
    pid_t child;

    m[0] = mutex_of(PTHREAD_MUTEX_NORMAL, 1);
    m[1] = mutex_of(PTHREAD_MUTEX_RECURSIVE, 1);
    EQ(in_thread(lock_and_end, &m[0]), 0, "a thread ends with it");
    EQ(pthread_mutex_lock(&m[0]), EOWNERDEAD, "the next one hears of it");
    EQ(pthread_mutex_consistent(&m[0]), 0, "and repairs it");
    EQ(pthread_mutex_unlock(&m[0]), 0, "unlock");
    EQ(pthread_mutex_lock(&m[0]), 0, "as before");
    pthread_mutex_unlock(&m[0]);

    child = fork();
    if (!child) {
        pthread_mutex_lock(&m[0]);
        pthread_mutex_lock(&m[1]);
        pthread_mutex_lock(&m[1]);
        kill(getpid(), SIGKILL);
    }
    /* It may be asleep here when the process is killed. */
    while (!m[1].word)
        sched_yield();
    EQ(pthread_mutex_lock(&m[1]), EOWNERDEAD, "a process is killed");
    EQ(pthread_mutex_lock(&m[0]), EOWNERDEAD, "with two of them");
    waitpid(child, NULL, 0);
    EQ(pthread_mutex_unlock(&m[0]), 0, "without a repair");
    EQ(pthread_mutex_lock(&m[0]), ENOTRECOVERABLE, "it is of no use any more");
    pthread_mutex_consistent(&m[1]);
    EQ(pthread_mutex_unlock(&m[1]), 0, "once is enough");
    EQ(m[1].word, 0, "and it is free");
    munmap(m, 4096);
    return TEST_PASS;
}

/* ------------------------------------------------------------ everything else ----- */

static int test_conditions(void)
{
    const clockid_t clocks[] = { CLOCK_REALTIME, CLOCK_MONOTONIC };
    pthread_condattr_t attr;
    pthread_cond_t c;

    pthread_condattr_init(&attr);
    EQ(pthread_condattr_setclock(&attr, CLOCK_PROCESS_CPUTIME_ID), EINVAL, "not this clock");
    for (int i = 0; i < 2; i++) {
        struct timespec soon = in_ms(clocks[i], 30), now;

        pthread_condattr_setclock(&attr, clocks[i]);
        pthread_cond_init(&c, &attr);
        pthread_mutex_lock(&mutex);
        EQ(pthread_cond_timedwait(&c, &mutex, &soon), ETIMEDOUT, "nobody signals");
        clock_gettime(clocks[i], &now);
        TEST_ASSERT(now.tv_sec > soon.tv_sec ||
                    (now.tv_sec == soon.tv_sec && now.tv_nsec >= soon.tv_nsec), "not too early");
        EQ(pthread_mutex_trylock(&mutex), EBUSY, "and this thread has the mutex");
        pthread_mutex_unlock(&mutex);
    }
    return TEST_PASS;
}

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile int readers, most_readers, wrong;

static void *read_and_write(void *argument)
{
    for (int i = 0; i < 200; i++) {
        if ((i + (int)(intptr_t)argument) % 10 == 0) {
            pthread_rwlock_wrlock(&rw);
            if (readers)
                wrong++;
            counter++;
            sched_yield();
            if (readers)
                wrong++;
        } else {
            pthread_rwlock_rdlock(&rw);
            int n = __atomic_add_fetch(&readers, 1, __ATOMIC_SEQ_CST);

            if (n > most_readers)
                most_readers = n;
            sched_yield();
            __atomic_sub_fetch(&readers, 1, __ATOMIC_SEQ_CST);
        }
        pthread_rwlock_unlock(&rw);
    }
    return NULL;
}

static void *try_write(void *argument)
{
    (void)argument;
    return (void *)(intptr_t)pthread_rwlock_trywrlock(&rw);
}

static int test_rwlock(void)
{
    pthread_t threads[MANY];
    struct timespec soon;

    counter = readers = most_readers = wrong = 0;
    for (int i = 0; i < MANY; i++)
        pthread_create(&threads[i], NULL, read_and_write, (void *)(intptr_t)i);
    for (int i = 0; i < MANY; i++)
        pthread_join(threads[i], NULL);
    EQ(wrong, 0, "nobody reads while one writes");
    EQ(counter, MANY * 20, "one writes at a time");
    TEST_ASSERT(most_readers > 1, "several read at a time");

    EQ(pthread_rwlock_rdlock(&rw), 0, "read");
    EQ(pthread_rwlock_rdlock(&rw), 0, "and again");
    EQ(in_thread(try_write, NULL), EBUSY, "nobody can write");
    soon = in_ms(CLOCK_REALTIME, 30);
    EQ(pthread_rwlock_timedwrlock(&rw, &soon), ETIMEDOUT, "until a time");
    pthread_rwlock_unlock(&rw);
    pthread_rwlock_unlock(&rw);
    EQ(pthread_rwlock_wrlock(&rw), 0, "write");
    EQ(pthread_rwlock_rdlock(&rw), EDEADLK, "this would never end");
    EQ(pthread_rwlock_unlock(&rw), 0, "unlock");
    return TEST_PASS;
}

static pthread_barrier_t barrier;
static pthread_spinlock_t spin;
static volatile int rounds[3], serial;

static void *meet(void *argument)
{
    for (int i = 0; i < 3; i++) {
        pthread_spin_lock(&spin);
        rounds[i]++;
        pthread_spin_unlock(&spin);
        if (pthread_barrier_wait(&barrier) == PTHREAD_BARRIER_SERIAL_THREAD)
            __atomic_add_fetch(&serial, 1, __ATOMIC_SEQ_CST);
        if (rounds[i] != MANY)
            argument = (void *)1;
    }
    return argument;
}

static int test_barrier(void)
{
    pthread_t threads[MANY];
    long bad = 0;

    memset((void *)rounds, 0, sizeof(rounds));
    serial = 0;
    pthread_spin_init(&spin, 0);
    EQ(pthread_barrier_init(&barrier, NULL, 0), EINVAL, "for nobody");
    pthread_barrier_init(&barrier, NULL, MANY);
    for (int i = 0; i < MANY; i++)
        pthread_create(&threads[i], NULL, meet, NULL);
    for (int i = 0; i < MANY; i++) {
        void *result;

        pthread_join(threads[i], &result);
        bad += (long)result;
    }
    EQ(bad, 0, "nobody goes on before all are there");
    EQ(serial, 3, "one of them is special");
    EQ(pthread_barrier_destroy(&barrier), 0, "destroy");
    return TEST_PASS;
}

static sem_t items;
static volatile int taken;

static void *take_items(void *argument)
{
    for (int i = 0; i < 100; i++) {
        sem_wait(&items);
        __atomic_add_fetch(&taken, 1, __ATOMIC_SEQ_CST);
    }
    return argument;
}

static int test_semaphore(void)
{
    pthread_t threads[MANY];
    struct timespec soon;
    int value;

    taken = 0;
    sem_init(&items, 0, 0);
    for (int i = 0; i < MANY; i++)
        pthread_create(&threads[i], NULL, take_items, NULL);
    for (int i = 0; i < MANY * 100 + 1; i++) {
        sem_post(&items);
        if (i % 50 == 0)
            sched_yield();
    }
    for (int i = 0; i < MANY; i++)
        pthread_join(threads[i], NULL);
    EQ(taken, MANY * 100, "all are taken");
    sem_getvalue(&items, &value);
    EQ(value, 1, "but one");
    EQ(sem_trywait(&items), 0, "that one");
    EQ(sem_trywait(&items), -1, "no more");
    EQ(errno, EAGAIN, "error");
    soon = in_ms(CLOCK_REALTIME, 30);
    EQ(sem_timedwait(&items, &soon), -1, "until a time");
    EQ(errno, ETIMEDOUT, "error");
    return TEST_PASS;
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t key;
static volatile int initialised, destroyed;

static void initialise(void)
{
    nap(20);
    initialised++;
}

static void destroy(void *value)
{
    destroyed++;
    /* Once more, in another round. */
    if (value == (void *)1)
        pthread_setspecific(key, (void *)2);
}

static void *use_once_and_key(void *argument)
{
    pthread_once(&once, initialise);
    if (initialised != 1 || pthread_getspecific(key))
        return (void *)1;
    pthread_setspecific(key, argument);
    sched_yield();
    return (void *)(intptr_t)(pthread_getspecific(key) != argument);
}

static int test_once_and_keys(void)
{
    pthread_t threads[MANY];
    pthread_key_t old;
    long bad = 0;

    destroyed = 0;
    EQ(pthread_key_create(&key, destroy), 0, "create a key");
    pthread_setspecific(key, (void *)77);
    for (int i = 0; i < MANY; i++)
        pthread_create(&threads[i], NULL, use_once_and_key, (void *)1);
    for (int i = 0; i < MANY; i++) {
        void *result;

        pthread_join(threads[i], &result);
        bad += (long)result;
    }
    EQ(bad, 0, "once, and a value for each");
    EQ(destroyed, MANY * 2, "destructors");
    EQ(pthread_getspecific(key), 77, "the value of this thread");
    old = key;
    EQ(pthread_key_delete(key), 0, "delete");
    EQ(pthread_key_create(&key, NULL), 0, "another one");
    EQ(key, old, "with the same number");
    EQ(pthread_getspecific(key), 0, "has no value");
    pthread_key_delete(key);
    return TEST_PASS;
}

static volatile sig_atomic_t signalled;
static pthread_t signalled_thread;

static void on_signal(int sig)
{
    signalled = sig;
    signalled_thread = pthread_self();
}

static void *sleep_until_signal(void *argument)
{
    while (!signalled)
        nap(1000);
    return argument;
}

static int test_signals_and_names(void)
{
    pthread_t thread;
    char name[16];
    sigset_t all, now;

    signal(SIGUSR1, on_signal);
    signalled = 0;
    pthread_create(&thread, NULL, sleep_until_signal, NULL);
    EQ(pthread_setname_np(thread, "worker 1"), 0, "the name of another thread");
    EQ(pthread_getname_np(thread, name, sizeof(name)), 0, "read it");
    TEST_ASSERT(!strcmp(name, "worker 1"), "the same");
    EQ(pthread_setname_np(thread, "more than 15 characters"), ERANGE, "too long");
    EQ(pthread_kill(thread, SIGUSR1), 0, "a signal for it");
    pthread_join(thread, NULL);
    TEST_ASSERT(signalled == SIGUSR1 && signalled_thread == thread, "it was the right one");
    signal(SIGUSR1, SIG_DFL);

    sigfillset(&all);
    EQ(sigismember(&all, 32), -1, "the signals of the library");
    all = ~0ULL;
    pthread_sigmask(SIG_BLOCK, &all, &now);
    pthread_sigmask(SIG_SETMASK, &now, &all);
    EQ(all >> 31 & 3, 0, "cannot be blocked");
    EQ(signal(32, SIG_IGN) == SIG_ERR, 1, "or handled");
    return TEST_PASS;
}

static void *go_to_tmp(void *argument)
{
    (void)argument;
    umask(027);
    return (void *)(long)chdir("/tmp");
}

static int test_directory(void)
{
    char before[256], now[256];
    mode_t mask = umask(022);
    pthread_t thread;
    void *result;
    int status;
    pid_t pid;

    TEST_ASSERT(getcwd(before, sizeof(before)) != NULL, "getcwd");
    pthread_create(&thread, NULL, go_to_tmp, NULL);
    pthread_join(thread, &result);
    EQ((long)result, 0, "chdir in a thread");
    TEST_ASSERT(getcwd(now, sizeof(now)) && !strcmp(now, "/tmp"), "is for all of them");
    EQ(umask(mask), 027, "and umask too");

    pid = fork();
    if (pid == 0)
        _exit(chdir("/") != 0);
    EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT(getcwd(now, sizeof(now)) && !strcmp(now, "/tmp"), "a child has its own");
    EQ(chdir(before), 0, "back");
    return TEST_PASS;
}

static volatile sig_atomic_t kills;

static void on_alarm(int sig)
{
    (void)sig;
    pthread_kill(pthread_self(), 0);
    kills++;
}

/* It holds a lock, so a handler that calls it too must not run meanwhile. */
static int test_kill_in_handler(void)
{
    const struct itimerval often = { { 0, 100 }, { 0, 100 } }, never = { { 0, 0 }, { 0, 0 } };

    kills = 0;
    signal(SIGALRM, on_alarm);
    setitimer(ITIMER_REAL, &often, NULL);
    while (kills < 300) {
        /* What an earlier system call left here must not matter. */
        __asm__ volatile("xorl %%r10d, %%r10d" ::: "r10");
        pthread_kill(pthread_self(), 0);
    }
    setitimer(ITIMER_REAL, &never, NULL);
    signal(SIGALRM, SIG_DFL);
    return TEST_PASS;
}

static int order;

static void before1(void) { order = order * 10 + 1; }
static void before2(void) { order = order * 10 + 2; }
static void after1(void) { order = order * 10 + 3; }
static void after2(void) { order = order * 10 + 4; }

static void *fork_in_thread(void *argument)
{
    pid_t child = fork();
    int status;

    (void)argument;
    if (!child) {
        pthread_t thread;
        void *result = NULL;
        int parent_order = order;

        /* It can have threads of its own, and uses the locks of the library. */
        if (pthread_create(&thread, NULL, return_argument, (void *)3) ||
            pthread_join(thread, &result) || result != (void *)3)
            _exit(1);
        free(malloc(100));
        fflush(stdout);
        _exit(parent_order == 2134 ? 0 : 2);
    }
    waitpid(child, &status, 0);
    return (void *)(intptr_t)status;
}

static int test_fork(void)
{
    int status;
    pid_t child = fork();

    /* In a process of its own, as the handlers stay. */
    if (!child) {
        pthread_atfork(before1, after1, after1);
        pthread_atfork(before2, after2, after2);
        if (in_thread(fork_in_thread, NULL))
            _exit(1);
        _exit(order == 2134 ? 0 : 2);
    }
    waitpid(child, &status, 0);
    EQ(status, 0, "fork() in a thread, and the order of the handlers");
    return TEST_PASS;
}

static int c11_thread(void *argument)
{
    mtx_lock(argument);
    counter++;
    mtx_unlock(argument);
    return -5;
}

static int test_c11(void)
{
    struct timespec soon;
    thrd_t thread;
    mtx_t m;
    cnd_t c;
    int result;

    counter = 0;
    EQ(mtx_init(&m, mtx_timed | mtx_recursive), thrd_success, "mutex");
    EQ(thrd_create(&thread, c11_thread, &m), thrd_success, "create");
    EQ(thrd_join(thread, &result), thrd_success, "join");
    EQ(result, -5, "its result");
    EQ(counter, 1, "it ran");
    cnd_init(&c);
    mtx_lock(&m);
    timespec_get(&soon, TIME_UTC);
    EQ(cnd_timedwait(&c, &m, &soon), thrd_timedout, "a condition");
    mtx_unlock(&m);
    return TEST_PASS;
}

/* --------------------------------------------------------------------- the heap ----- */

static unsigned char *volatile shared_blocks[64];
static volatile bool heap_done;

/* Put blocks where the other threads find them, and check and free what was there. */
static void *swap_blocks(void *argument)
{
    unsigned random = (unsigned)(long)argument * 7919 + 1;
    long bad = 0;

    for (int i = 0; i < 4000; i++) {
        unsigned char *block, *other;
        size_t size;

        random = random * 1103515245 + 12345;
        size = 2 + (random >> 16) % ((random >> 8) % 32 ? 300 : 40000);
        block = malloc(size);
        if (!block)
            return (void *)-1L;
        block[0] = block[size - 1] = (unsigned char)size;
        block[1] = size == 2 ? block[1] : (unsigned char)~size;
        other = __atomic_exchange_n(&shared_blocks[(random >> 20) % 64], block,
                                    __ATOMIC_ACQ_REL);
        if (other && malloc_usable_size(other) > 16)
            bad += other[1] != (unsigned char)~other[0];
        free(other);
    }
    return (void *)bad;
}

static void *use_heap_until_done(void *argument)
{
    while (!heap_done)
        free(malloc(20000));
    return argument;
}

static void *keep_cache(void *argument)
{
    void *blocks[20];

    for (int i = 0; i < 20; i++)
        blocks[i] = malloc(4000);
    for (int i = 0; i < 20; i++)
        free(blocks[i]);
    return argument;
}

static int test_heap(void)
{
    pthread_t threads[MANY];
    void *result;
    long bad = 0, before = 0;

    for (long i = 0; i < MANY; i++)
        EQ(pthread_create(&threads[i], NULL, swap_blocks, (void *)i), 0, "create");
    for (int i = 0; i < MANY; i++) {
        pthread_join(threads[i], &result);
        bad += (long)result;
    }
    EQ(bad, 0, "blocks that another thread frees");
    for (int i = 0; i < 64; i++) {
        free(shared_blocks[i]);
        shared_blocks[i] = NULL;
    }

    /* What a thread kept for itself is used again when it has ended. */
    for (int i = 0; i < 300; i++) {
        in_thread(keep_cache, NULL);
        if (i == 20)
            before = status_of("VmSize:");
    }
    TEST_ASSERT(status_of("VmSize:") <= before + 64, "threads leave no memory behind");

    /* The child has a heap that works, whatever the other thread was doing. */
    heap_done = false;
    pthread_create(&threads[0], NULL, use_heap_until_done, NULL);
    for (int i = 0; i < 40; i++) {
        int status = -1;
        pid_t child = fork();

        if (!child) {
            alarm(5);
            for (int k = 0; k < 50; k++)
                free(malloc(20000));
            _exit(0);
        }
        waitpid(child, &status, 0);
        bad += status != 0;
    }
    heap_done = true;
    pthread_join(threads[0], NULL);
    EQ(bad, 0, "fork() while another thread uses the heap");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "join", test_join, false },
    { "detach", test_detach, false },
    { "attributes", test_attributes, false },
    { "ends_process", test_ends_process, false },
    { "cancel", test_cancel, false },
    { "mutexes", test_mutexes, false },
    { "robust", test_robust, false },
    { "conditions", test_conditions, false },
    { "rwlock", test_rwlock, false },
    { "barrier", test_barrier, false },
    { "semaphore", test_semaphore, false },
    { "once_and_keys", test_once_and_keys, false },
    { "signals_and_names", test_signals_and_names, false },
    { "directory", test_directory, false },
    { "kill_in_handler", test_kill_in_handler, false },
    { "fork", test_fork, false },
    { "heap", test_heap, false },
    { "c11", test_c11, false },
};

struct test_suite test_threads = {
    .name = "Threads",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
