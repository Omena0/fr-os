/*
 * test_futex.c - futex(2): time limits, bit sets, requeueing, and locks of threads that end.
 */
#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <uapi/syscall.h>
#include <unistd.h>

#define MS 1000000L

static long futex(volatile uint32_t *word, int op, uint32_t value, const void *timeout,
                  volatile uint32_t *word2, uint32_t value3)
{
    register const void *r10 asm("r10") = timeout;
    register volatile uint32_t *r8 asm("r8") = word2;
    register long r9 asm("r9") = value3;
    long ret;

    asm volatile("syscall"
                 : "=a"(ret)
                 : "a"(SYS_futex), "D"(word), "S"((long)op), "d"((long)value), "r"(r10), "r"(r8),
                   "r"(r9)
                 : "rcx", "r11", "memory");
    return ret;
}

static long robust_syscall(long number, const void *a, const void *b, const void *c)
{
    long ret;

    asm volatile("syscall" : "=a"(ret) : "a"(number), "D"(a), "S"(b), "d"(c)
                 : "rcx", "r11", "memory");
    return ret;
}

static long now_ms(int clock)
{
    struct timespec ts;

    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / MS;
}

static void nap(long ms)
{
    nanosleep(&(struct timespec){ ms / 1000, ms % 1000 * MS }, NULL);
}

static struct timespec in_ms(int clock, long ms)
{
    struct timespec ts;

    clock_gettime(clock, &ts);
    ts.tv_nsec += ms * MS;
    ts.tv_sec += ts.tv_nsec / 1000000000;
    ts.tv_nsec %= 1000000000;
    return ts;
}

static int test_timeout(void)
{
    const int clocks[] = { CLOCK_MONOTONIC, CLOCK_REALTIME };
    volatile uint32_t word = 7;
    struct timespec ts = { 0, 30 * MS };
    long start = now_ms(CLOCK_MONOTONIC), took;

    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT, 7, &ts, NULL, 0), -ETIMEDOUT, "a time from now");
    took = now_ms(CLOCK_MONOTONIC) - start;
    TEST_ASSERT(took >= 29 && took < 1000, "and not at once");
    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT, 8, &ts, NULL, 0), -EAGAIN, "another value");

    for (int i = 0; i < 2; i++) {
        int op = FUTEX_WAIT_BITSET_PRIVATE | (i ? FUTEX_CLOCK_REALTIME : 0);

        ts = in_ms(clocks[i], 30);
        start = now_ms(CLOCK_MONOTONIC);
        TEST_ASSERT_EQ(futex(&word, op, 7, &ts, NULL, ~0u), -ETIMEDOUT, "a time of a clock");
        took = now_ms(CLOCK_MONOTONIC) - start;
        TEST_ASSERT(took >= 29 && took < 1000, "and not at once");
        TEST_ASSERT_EQ(futex(&word, op, 7, &ts, NULL, ~0u), -ETIMEDOUT, "in the past");
    }
    ts = (struct timespec){ 0, 1000000000 };
    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT, 7, &ts, NULL, 0), -EINVAL, "no such time");
    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT, 7, (void *)8, NULL, 0), -EFAULT, "no memory");
    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT_BITSET, 7, NULL, NULL, 0), -EINVAL, "no bits");
    TEST_ASSERT_EQ(futex((void *)((char *)&word + 1), FUTEX_WAKE, 1, NULL, NULL, 0), -EINVAL,
                   "not aligned");
    return TEST_PASS;
}

static volatile sig_atomic_t alarms;

static void on_alarm(int sig)
{
    (void)sig;
    alarms++;
}

static int test_signals(void)
{
    struct sigaction act = { .sa_handler = on_alarm, .sa_flags = SA_RESTART };
    struct itimerval once = { { 0, 0 }, { 0, 20000 } };
    struct timespec ts = { 5, 0 };
    volatile uint32_t word = 0;

    alarms = 0;
    sigaction(SIGALRM, &act, NULL);
    setitimer(ITIMER_REAL, &once, NULL);
    TEST_ASSERT_EQ(futex(&word, FUTEX_WAIT, 0, &ts, NULL, 0), -EINTR, "a handler ends it");
    TEST_ASSERT_EQ(alarms, 1, "which has run");
    signal(SIGALRM, SIG_DFL);
    return TEST_PASS;
}

/* Threads that wait, each with its own bit. */
static volatile uint32_t words[2], ready, awake;

static void *wait_with_bit(void *bit)
{
    __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
    futex(&words[0], FUTEX_WAIT_BITSET, 0, NULL, NULL, 1u << (uintptr_t)bit);
    __atomic_or_fetch(&awake, 1u << (uintptr_t)bit, __ATOMIC_SEQ_CST);
    return NULL;
}

static void start(pthread_t *threads, int n)
{
    words[0] = words[1] = ready = awake = 0;
    for (int i = 0; i < n; i++)
        pthread_create(&threads[i], NULL, wait_with_bit, (void *)(uintptr_t)i);
    while (ready != (uint32_t)n)
        nap(10);
    nap(50);
}

static int test_bits(void)
{
    pthread_t threads[3];
    uint32_t after_first;
    long first, rest;

    start(threads, 3);
    first = futex(&words[0], FUTEX_WAKE_BITSET, 10, NULL, NULL, 2 | 32);
    nap(50);
    after_first = awake;
    rest = futex(&words[0], FUTEX_WAKE, 10, NULL, NULL, 0);
    for (int i = 0; i < 3; i++)
        pthread_join(threads[i], NULL);
    TEST_ASSERT_EQ(first, 1, "one has this bit");
    TEST_ASSERT_EQ(after_first, 2, "the right one");
    TEST_ASSERT_EQ(rest, 2, "FUTEX_WAKE is for all bits");
    return TEST_PASS;
}

static int test_requeue(void)
{
    pthread_t threads[4];
    long wrong, moved, none, rest;
    uint32_t awake_then;

    start(threads, 4);
    wrong = futex(&words[0], FUTEX_CMP_REQUEUE, 1, (void *)10, &words[1], 5);
    moved = futex(&words[0], FUTEX_CMP_REQUEUE, 1, (void *)2, &words[1], 0);
    nap(50);
    awake_then = awake;
    none = futex(&words[1], FUTEX_WAKE, 10, NULL, NULL, 0);
    /* To the same word: nothing may get lost or go round for ever. */
    rest = futex(&words[0], FUTEX_REQUEUE, 0, (void *)10, &words[0], 0);
    rest = rest * 10 + futex(&words[0], FUTEX_WAKE, 10, NULL, NULL, 0);
    for (int i = 0; i < 4; i++)
        pthread_join(threads[i], NULL);
    TEST_ASSERT_EQ(wrong, -EAGAIN, "another value");
    TEST_ASSERT_EQ(moved, 3, "one awake and two moved");
    TEST_ASSERT_EQ(__builtin_popcount(awake_then), 1, "only one runs");
    TEST_ASSERT_EQ(none, 2, "two wait for the other word");
    TEST_ASSERT_EQ(rest, 11, "the last one");
    return TEST_PASS;
}

/* What two processes share: a lock with its place in a list. */
struct shared {
    struct robust_list entry;
    volatile uint32_t word;
};

static int robust_case(struct shared *s, bool pending, bool exec)
{
    pid_t child;
    int status;

    s->word = 0;
    child = fork();
    if (!child) {
        static struct robust_list_head head;
        char *argv[] = { "true", NULL };
        void *got;
        size_t size;

        head.list.next = pending ? &head.list : &s->entry;
        head.list_op_pending = pending ? &s->entry : NULL;
        s->entry.next = &head.list;
        head.futex_offset = (long)offsetof(struct shared, word);
        if (robust_syscall(SYS_set_robust_list, &head, (void *)1, NULL) != -EINVAL ||
            robust_syscall(SYS_set_robust_list, &head, (void *)sizeof(head), NULL) ||
            robust_syscall(SYS_get_robust_list, NULL, &got, &size) || got != &head)
            _exit(1);
        s->word = (uint32_t)gettid() | FUTEX_WAITERS;
        nap(50);
        if (exec)
            execv("/bin/true", argv);
        _exit(0);
    }
    while (!s->word)
        nap(10);
    futex(&s->word, FUTEX_WAIT, (uint32_t)child | FUTEX_WAITERS,
          &(struct timespec){ 5, 0 }, NULL, 0);
    waitpid(child, &status, 0);
    TEST_ASSERT_EQ(status, 0, "the child");
    TEST_ASSERT_EQ(s->word, FUTEX_OWNER_DIED | FUTEX_WAITERS, "its lock");
    return TEST_PASS;
}

static int test_robust(void)
{
    struct shared *s = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int rc = robust_case(s, false, false);

    if (rc == TEST_PASS)
        rc = robust_case(s, true, false);
    if (rc == TEST_PASS)
        rc = robust_case(s, false, true);
    munmap(s, 4096);
    return rc;
}

/* A list that makes no sense must not hurt anybody. */
static int test_robust_nonsense(void)
{
    int status;
    pid_t child = fork();

    if (!child) {
        static struct robust_list_head head;
        static struct robust_list loop = { &loop };

        head.list.next = &loop;
        head.futex_offset = 3;
        head.list_op_pending = (void *)0xFFFFFFFF80000000;
        robust_syscall(SYS_set_robust_list, &head, (void *)sizeof(head), NULL);
        _exit(0);
    }
    waitpid(child, &status, 0);
    TEST_ASSERT_EQ(status, 0, "a circle and a kernel address");
    child = fork();
    if (!child) {
        robust_syscall(SYS_set_robust_list, (void *)0xFFFFFFFF80000000,
                       (void *)sizeof(struct robust_list_head), NULL);
        _exit(0);
    }
    waitpid(child, &status, 0);
    TEST_ASSERT_EQ(status, 0, "no list at all");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "timeout", test_timeout, false },
    { "signals", test_signals, false },
    { "bits", test_bits, false },
    { "requeue", test_requeue, false },
    { "robust", test_robust, false },
    { "robust_nonsense", test_robust_nonsense, false },
};

struct test_suite test_futex = {
    .name = "Futexes",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
