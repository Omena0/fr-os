/*
 * test_wall_clock.c - setting CLOCK_REALTIME and its speed, and who waits for it meanwhile.
 */

#include "test_framework.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/timex.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MS   1000000LL
#define SEC  1000000000LL
#define HOUR (3600 * SEC)

static int64_t clock_ns(clockid_t clock)
{
    struct timespec ts;

    clock_gettime(clock, &ts);
    return ts.tv_sec * SEC + ts.tv_nsec;
}

static struct timespec to_timespec(int64_t ns)
{
    return (struct timespec){ ns / SEC, ns % SEC };
}

/* How far the clock is ahead of the monotonic one. */
static int64_t offset_now(void)
{
    return clock_ns(CLOCK_REALTIME) - clock_ns(CLOCK_MONOTONIC);
}

static int64_t right_offset;

static int set_offset(int64_t offset)
{
    struct timespec ts = to_timespec(clock_ns(CLOCK_MONOTONIC) + offset);

    return clock_settime(CLOCK_REALTIME, &ts);
}

/* Other tests look at the times of files. */
static void put_right(void)
{
    struct timex tx = { .modes = ADJ_TICK | ADJ_FREQUENCY, .tick = 10000 };

    adjtimex(&tx);
    set_offset(right_offset);
}

static int is_near(int64_t value, int64_t wanted, int64_t tolerance)
{
    return value > wanted - tolerance && value < wanted + tolerance;
}

static int test_set(void)
{
    int64_t before = clock_ns(CLOCK_MONOTONIC);
    struct timeval tv;

    TEST_ASSERT_EQ(set_offset(right_offset + 24 * HOUR), 0, "set");
    TEST_ASSERT(is_near(offset_now(), right_offset + 24 * HOUR, 200 * MS), "it is a day later");
    TEST_ASSERT(is_near(clock_ns(CLOCK_MONOTONIC), before, 2 * SEC), "only for that clock");
    TEST_ASSERT_EQ(gettimeofday(&tv, NULL), 0, "gettimeofday");
    tv.tv_sec -= 48 * 3600;
    TEST_ASSERT_EQ(settimeofday(&tv, NULL), 0, "settimeofday");
    TEST_ASSERT(is_near(offset_now(), right_offset - 24 * HOUR, 200 * MS), "a day earlier");
    return TEST_PASS;
}

static int test_set_errors(void)
{
    struct timespec now, bad = { 1000000000, 1000000000 }, early = { 0, 0 };
    struct timex tx = { .modes = ADJ_TICK, .tick = 20000 };
    int status;
    pid_t pid;

    clock_gettime(CLOCK_REALTIME, &now);
    TEST_ASSERT(clock_settime(CLOCK_MONOTONIC, &now) < 0 && errno == EINVAL, "another clock");
    TEST_ASSERT(clock_settime(CLOCK_REALTIME, &bad) < 0 && errno == EINVAL, "too many ns");
    TEST_ASSERT(clock_settime(CLOCK_REALTIME, &early) < 0 && errno == EINVAL,
                "the system started before 1970");
    TEST_ASSERT(clock_settime(CLOCK_REALTIME, (void *)8) < 0 && errno == EFAULT, "a bad pointer");
    TEST_ASSERT(adjtimex(&tx) < 0 && errno == EINVAL, "twice as fast");
    tx = (struct timex){ .modes = ADJ_OFFSET };
    TEST_ASSERT(adjtimex(&tx) < 0 && errno == EINVAL, "ADJ_OFFSET is not supported");
    pid = fork();
    if (pid == 0) {
        int ok = setuid(1000) == 0 && clock_settime(CLOCK_REALTIME, &now) < 0 && errno == EPERM;

        tx = (struct timex){ .modes = ADJ_TICK, .tick = 10000 };
        ok = ok && adjtimex(&tx) < 0 && errno == EPERM;
        tx.modes = 0;
        _exit(ok && adjtimex(&tx) >= 0 && tx.tick == 10000 ? 0 : 1);
    }
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(status, 0, "users may only look");
    return TEST_PASS;
}

/* ===== who waits for a time ===== */

static sem_t never;

static void *sleep_an_hour(void *argument)
{
    struct timespec until = to_timespec(clock_ns(CLOCK_REALTIME) + HOUR);

    (void)argument;
    return (void *)(long)clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &until, NULL);
}

static void *wait_an_hour(void *argument)
{
    struct timespec until = to_timespec(clock_ns(CLOCK_REALTIME) + HOUR);

    (void)argument;
    return (void *)(long)(sem_timedwait(&never, &until) < 0 ? errno : 0);
}

static int test_sleepers(void)
{
    struct timespec until = to_timespec(clock_ns(CLOCK_REALTIME) + 100 * MS);
    pthread_t sleeper, waiter;
    int64_t start;
    void *result;

    sem_init(&never, 0, 0);
    pthread_create(&sleeper, NULL, sleep_an_hour, NULL);
    pthread_create(&waiter, NULL, wait_an_hour, NULL);
    usleep(20000);
    TEST_ASSERT_EQ(set_offset(right_offset + 2 * HOUR), 0, "two hours later");
    pthread_join(sleeper, &result);
    TEST_ASSERT_EQ((long)result, 0, "a sleep until then ends");
    pthread_join(waiter, &result);
    TEST_ASSERT_EQ((long)result, ETIMEDOUT, "and a wait");

    /* The clock goes back while this waits, and it is 300 ms until then. */
    set_offset(right_offset);
    until = to_timespec(clock_ns(CLOCK_REALTIME) + 100 * MS);
    start = clock_ns(CLOCK_MONOTONIC);
    TEST_ASSERT_EQ(set_offset(right_offset - 200 * MS), 0, "a little earlier");
    clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &until, NULL);
    TEST_ASSERT(clock_ns(CLOCK_MONOTONIC) - start >= 290 * MS, "the sleep is longer");
    return TEST_PASS;
}

static int start_timer(int fd, int flags, int64_t value, int64_t interval)
{
    struct itimerspec its = { to_timespec(interval), to_timespec(value) };

    return timerfd_settime(fd, flags, &its, NULL);
}

static int is_ready(int fd, int ms)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };

    return poll(&p, 1, ms);
}

static int test_timers_follow(void)
{
    int absolute = timerfd_create(CLOCK_REALTIME, 0), relative = timerfd_create(CLOCK_REALTIME, 0);
    uint64_t times;

    start_timer(absolute, TFD_TIMER_ABSTIME, clock_ns(CLOCK_REALTIME) + HOUR, HOUR);
    start_timer(relative, 0, HOUR, 0);
    TEST_ASSERT_EQ(set_offset(right_offset + 3 * HOUR + 60 * SEC), 0, "three hours later");
    TEST_ASSERT_EQ(is_ready(absolute, 2000), 1, "the time has come");
    TEST_ASSERT_EQ(read(absolute, &times, sizeof(times)), 8, "read");
    TEST_ASSERT_EQ(times, 3, "three times");
    TEST_ASSERT_EQ(is_ready(relative, 0), 0, "an hour from now is still that");

    start_timer(absolute, TFD_TIMER_ABSTIME, clock_ns(CLOCK_REALTIME) + 50 * MS, 0);
    set_offset(right_offset);
    TEST_ASSERT_EQ(is_ready(absolute, 120), 0, "not yet, the clock went back");
    set_offset(right_offset + 4 * HOUR);
    TEST_ASSERT_EQ(is_ready(absolute, 2000), 1, "now");
    close(absolute);
    close(relative);
    return TEST_PASS;
}

static int test_cancel_on_set(void)
{
    int fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
    struct timex tx = { .modes = ADJ_TICK, .tick = 10000 };
    uint64_t times;

    start_timer(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET,
                clock_ns(CLOCK_REALTIME) + 10 * HOUR, 0);
    adjtimex(&tx);
    TEST_ASSERT_EQ(is_ready(fd, 0), 0, "another speed is no jump");
    set_offset(right_offset + HOUR);
    TEST_ASSERT_EQ(is_ready(fd, 2000), 1, "it tells that the clock was set");
    TEST_ASSERT(read(fd, &times, sizeof(times)) < 0 && errno == ECANCELED, "ECANCELED");
    TEST_ASSERT(read(fd, &times, sizeof(times)) < 0 && errno == EAGAIN, "once");
    close(fd);
    return TEST_PASS;
}

/* ===== speed ===== */

/* How much more than `ms` the clock goes in that time, in ns. */
static int64_t gain_in(int ms)
{
    int64_t before = offset_now(), start = clock_ns(CLOCK_MONOTONIC);

    usleep(ms * 1000);
    /* What is asked for is for the time that it really took. */
    return (offset_now() - before) * ms * MS / (clock_ns(CLOCK_MONOTONIC) - start);
}

static int test_speed(void)
{
    struct timex tx = { .modes = ADJ_TICK, .tick = 11000 };
    int64_t gain;

    TEST_ASSERT(adjtimex(&tx) >= 0, "a tenth faster");
    gain = gain_in(200);
    TEST_ASSERT(is_near(gain, 20 * MS, MS), "20 ms more in 200");
    tx = (struct timex){ .modes = ADJ_TICK, .tick = 9000 };
    TEST_ASSERT(adjtimex(&tx) >= 0, "a tenth slower");
    gain = gain_in(200);
    TEST_ASSERT(is_near(gain, -20 * MS, MS), "20 ms less");
    put_right();

    tx = (struct timex){ .modes = ADJ_FREQUENCY | ADJ_STATUS, .freq = 1000L << 16 };
    TEST_ASSERT_EQ(adjtimex(&tx), TIME_OK, "the clock is right");
    TEST_ASSERT_EQ(tx.freq, 500 << 16, "not more than the limit");
    put_right();
    tx.modes = 0;
    TEST_ASSERT_EQ(adjtimex(&tx), TIME_ERROR, "nobody knows after it was set");
    TEST_ASSERT_EQ(tx.freq, 0, "as fast as before");

    tx = (struct timex){ .modes = ADJ_SETOFFSET | ADJ_NANO, .time = { -5, 500000000 } };
    gain = offset_now();
    TEST_ASSERT(adjtimex(&tx) >= 0, "4.5 s back");
    TEST_ASSERT(is_near(offset_now() - gain, -4500 * MS, 100 * MS), "at once");
    tx.modes = ADJ_MICRO;
    adjtimex(&tx);
    return TEST_PASS;
}

static int test_adjtime(void)
{
    struct timeval more = { 0, 100 }, none = { 0, 0 }, left;
    int64_t before = offset_now(), until = clock_ns(CLOCK_MONOTONIC) + 5 * SEC;

    /* At 500 us each second, this takes 200 ms. */
    TEST_ASSERT_EQ(adjtime(&more, NULL), 0, "100 us more");
    usleep(20000);
    TEST_ASSERT_EQ(adjtime(NULL, &left), 0, "ask");
    TEST_ASSERT(left.tv_sec == 0 && left.tv_usec < 100, "some of it is done");
    while (left.tv_usec && clock_ns(CLOCK_MONOTONIC) < until) {
        usleep(20000);
        adjtime(NULL, &left);
    }
    usleep(5000);
    TEST_ASSERT(is_near(offset_now() - before, 100000, 30000), "all of it, and not more");

    more.tv_usec = 999999;
    more.tv_sec = -2;
    adjtime(&more, NULL);
    TEST_ASSERT_EQ(adjtime(&none, &left), 0, "enough");
    TEST_ASSERT(left.tv_sec == -1 && left.tv_usec < 20000, "about a second was left");
    return TEST_PASS;
}

static int run_right(int (*test)(void))
{
    int rc;

    if (!right_offset)
        right_offset = offset_now();
    rc = test();
    put_right();
    return rc;
}

static int run_set(void) { return run_right(test_set); }
static int run_set_errors(void) { return run_right(test_set_errors); }
static int run_sleepers(void) { return run_right(test_sleepers); }
static int run_timers_follow(void) { return run_right(test_timers_follow); }
static int run_cancel_on_set(void) { return run_right(test_cancel_on_set); }
static int run_speed(void) { return run_right(test_speed); }
static int run_adjtime(void) { return run_right(test_adjtime); }

static struct test_case wall_clock_cases[] = {
    { "set", run_set, false },
    { "set_errors", run_set_errors, false },
    { "sleepers", run_sleepers, false },
    { "timers_follow", run_timers_follow, false },
    { "cancel_on_set", run_cancel_on_set, false },
    { "speed", run_speed, false },
    { "adjtime", run_adjtime, false },
};

struct test_suite test_wall_clock = {
    .name = "Wall Clock",
    .cases = wall_clock_cases,
    .num_cases = sizeof(wall_clock_cases) / sizeof(wall_clock_cases[0]),
};
