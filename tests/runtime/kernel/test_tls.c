/*
 * test_tls.c - thread-local variables: where they are, what they start with, and that no two
 * threads share them.
 */

#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>

/* Of several sizes, with values and without, and one that needs more than the usual alignment. */
static __thread char letter = 'a';
static __thread uint64_t number = 0x0123456789abcdef;
static __thread char five[5];
static __thread struct { char c[48]; } aligned __attribute__((aligned(256))) = { "aligned" };
static __thread int empty;

/* Through a pointer, which the compiler makes from the word at the thread pointer. */
static __attribute__((noinline)) void set(int *to, int value)
{
    *to = value;
}

static bool is_new(void)
{
    int *volatile at = &empty;

    return letter == 'a' && number == 0x0123456789abcdef && !five[0] && !five[4] &&
           aligned.c[0] == 'a' && aligned.c[6] == 'd' && !empty && !*at && at == &empty &&
           (uintptr_t)&aligned % 256 == 0 && (uintptr_t)&number % 8 == 0;
}

static void change(int value)
{
    letter = 'z';
    number = (uint64_t)value;
    five[0] = five[4] = 1;
    aligned.c[0] = 'x';
    set(&empty, value);
}

static void *in_thread(void *result)
{
    bool *ok = result;

    *ok = is_new();
    change(2);
    *ok = *ok && empty == 2 && number == 2;
    errno = 77;
    return &empty;
}

static int test_first_thread(void)
{
    TEST_ASSERT(is_new(), "all variables start as the program says");
    return TEST_PASS;
}

static int test_threads(void)
{
    bool ok = false;
    pthread_t thread;
    void *theirs;

    change(1);
    errno = 5;
    TEST_ASSERT_EQ(pthread_create(&thread, NULL, in_thread, &ok), 0, "a thread");
    TEST_ASSERT_EQ(pthread_join(thread, &theirs), 0, "it ends");
    TEST_ASSERT(ok, "its variables are new, and not a copy of those here");
    TEST_ASSERT(theirs != &empty, "they are somewhere else");
    TEST_ASSERT(empty == 1 && number == 1 && letter == 'z', "ours have not changed");
    TEST_ASSERT_EQ(errno, 5, "nor has errno");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "first_thread", test_first_thread, false },
    { "threads", test_threads, false },
};

struct test_suite test_tls = {
    .name = "Thread-Local Storage",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
