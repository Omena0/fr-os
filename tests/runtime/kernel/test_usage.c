/*
 * test_usage.c - CPU time: getrusage, times, the CPU clocks and wait4 with a rusage.
 *
 * How much CPU time a loop gets is up to the host, so the loops run until the clock under
 * test has moved, and what is compared is how the clocks relate.
 */

#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MS 1000000LL

static int64_t clock_ns(clockid_t clock)
{
    struct timespec ts = { 0 };

    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000 * MS + ts.tv_nsec;
}

static int64_t timeval_ns(const struct timeval *tv)
{
    return tv->tv_sec * 1000 * MS + tv->tv_usec * 1000;
}

static int64_t used_ns(int who)
{
    struct rusage usage;

    return getrusage(who, &usage) < 0 ? -1
                                      : timeval_ns(&usage.ru_utime) + timeval_ns(&usage.ru_stime);
}

/* Compute for this much CPU time, in the program and not in the kernel. */
static void compute(int64_t ns)
{
    int64_t start = clock_ns(CLOCK_THREAD_CPUTIME_ID);

    while (clock_ns(CLOCK_THREAD_CPUTIME_ID) - start < ns)
        for (volatile int i = 0; i < 100000; i++)
            ;
}

static int test_sleep_is_free(void)
{
    int64_t cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID), wall = clock_ns(CLOCK_MONOTONIC);

    usleep(60000);
    cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    wall = clock_ns(CLOCK_MONOTONIC) - wall;
    TEST_ASSERT(wall >= 60 * MS, "it slept");
    TEST_ASSERT(cpu > 0 && cpu < wall / 2, "sleeping takes no CPU time");
    return TEST_PASS;
}

static int test_computing_counts(void)
{
    int64_t wall = clock_ns(CLOCK_MONOTONIC), cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID);

    compute(40 * MS);
    cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    wall = clock_ns(CLOCK_MONOTONIC) - wall;
    TEST_ASSERT(cpu >= 40 * MS, "the process has used what its thread did");
    TEST_ASSERT(cpu <= wall, "one thread uses no more than the time that passed");
    return TEST_PASS;
}

static int test_user_and_system(void)
{
    struct rusage before, after;
    int64_t user, system;

    TEST_ASSERT_EQ(getrusage(RUSAGE_SELF, &before), 0, "getrusage");
    compute(100 * MS);
    TEST_ASSERT_EQ(getrusage(RUSAGE_SELF, &after), 0, "getrusage");
    user = timeval_ns(&after.ru_utime) - timeval_ns(&before.ru_utime);
    system = timeval_ns(&after.ru_stime) - timeval_ns(&before.ru_stime);
    TEST_ASSERT(user >= 0 && system >= 0, "neither runs backwards");
    TEST_ASSERT(user + system >= 99 * MS, "both together are the time");
    TEST_ASSERT(after.ru_nvcsw >= before.ru_nvcsw, "switches are counted");
    usleep(1000);
    getrusage(RUSAGE_SELF, &after);
    TEST_ASSERT(after.ru_nvcsw > before.ru_nvcsw, "going to sleep is a voluntary switch");
    return TEST_PASS;
}

static int test_monotonic(void)
{
    int64_t user = 0, system = 0;

    for (int i = 0; i < 2000; i++) {
        struct rusage u;

        getrusage(RUSAGE_SELF, &u);
        if (timeval_ns(&u.ru_utime) < user || timeval_ns(&u.ru_stime) < system)
            TEST_ASSERT(false, "the parts never become less");
        user = timeval_ns(&u.ru_utime);
        system = timeval_ns(&u.ru_stime);
    }
    return TEST_PASS;
}

static void *compute_thread(void *arg)
{
    compute(30 * MS);
    return arg;
}

static int test_ended_thread_counts(void)
{
    int64_t process = used_ns(RUSAGE_SELF), own = used_ns(RUSAGE_THREAD);
    pthread_t thread;

    TEST_ASSERT_EQ(pthread_create(&thread, NULL, compute_thread, NULL), 0, "a thread");
    pthread_join(thread, NULL);
    TEST_ASSERT(used_ns(RUSAGE_SELF) - process >= 29 * MS, "it still counts for the process");
    TEST_ASSERT(used_ns(RUSAGE_THREAD) - own < 29 * MS, "and not for this thread");
    return TEST_PASS;
}

static int test_children(void)
{
    int64_t before = used_ns(RUSAGE_CHILDREN), during;
    struct rusage usage;
    struct tms start, end;
    siginfo_t info;
    pid_t pid;

    TEST_ASSERT(times(&start) != (clock_t)-1, "times");
    pid = fork();
    if (pid == 0) {
        /* What a grandchild used comes with its parent. */
        pid = fork();
        if (pid == 0) {
            compute(30 * MS);
            _exit(0);
        }
        waitpid(pid, NULL, 0);
        _exit(used_ns(RUSAGE_CHILDREN) < 29 * MS);
    }
    TEST_ASSERT_EQ(waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT), 0, "it ends");
    TEST_ASSERT_EQ(info.si_status, 0, "the child has the time of the grandchild");
    during = used_ns(RUSAGE_CHILDREN);
    TEST_ASSERT_EQ(during, before, "a child counts when it was waited for");
    TEST_ASSERT_EQ(wait4(pid, NULL, 0, &usage), pid, "wait4");
    TEST_ASSERT(timeval_ns(&usage.ru_utime) + timeval_ns(&usage.ru_stime) < 29 * MS,
                "wait4 tells only about the child itself");
    TEST_ASSERT(used_ns(RUSAGE_CHILDREN) - before >= 29 * MS, "and then it counts");
    times(&end);
    TEST_ASSERT(end.tms_cutime + end.tms_cstime > start.tms_cutime + start.tms_cstime,
                "times counts children too");
    return TEST_PASS;
}

static int test_faults(void)
{
    static volatile char pages[16 * 4096];
    struct rusage before, after;

    getrusage(RUSAGE_SELF, &before);
    for (size_t i = 0; i < sizeof(pages); i += 4096)
        pages[i] = 1;
    getrusage(RUSAGE_SELF, &after);
    TEST_ASSERT(after.ru_minflt - before.ru_minflt >= 14, "each new page is a fault");
    return TEST_PASS;
}

/* Use this much more memory, and give it back. */
static int touch(size_t size)
{
    char *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (p == MAP_FAILED)
        return -1;
    for (size_t i = 0; i < size; i += 4096)
        p[i] = 1;
    return munmap(p, size);
}

static int test_memory_peak(void)
{
    const long kib = 8192;
    struct rusage before, after, child;
    int status;
    pid_t pid;

    getrusage(RUSAGE_SELF, &before);
    TEST_ASSERT(before.ru_maxrss > 0, "a process has memory");
    TEST_ASSERT_EQ(touch(kib * 1024), 0, "use some");
    getrusage(RUSAGE_SELF, &after);
    TEST_ASSERT_GE(after.ru_maxrss, kib, "it counts after it was given back");
    TEST_ASSERT_EQ(touch(kib * 1024), 0, "use the same again");
    getrusage(RUSAGE_SELF, &before);
    TEST_ASSERT(before.ru_maxrss < after.ru_maxrss + kib / 2, "a peak is not a sum");

    pid = fork();
    if (pid == 0)
        _exit(touch(4 * kib * 1024) != 0);
    TEST_ASSERT_EQ(wait4(pid, &status, 0, &child), pid, "wait4");
    TEST_ASSERT_EQ(status, 0, "the child had its memory");
    TEST_ASSERT_GE(child.ru_maxrss, 4 * kib, "what the child had");
    getrusage(RUSAGE_CHILDREN, &child);
    TEST_ASSERT_GE(child.ru_maxrss, 4 * kib, "the largest child");
    getrusage(RUSAGE_SELF, &after);
    TEST_ASSERT(after.ru_maxrss < 4 * kib, "which is not the parent");
    return TEST_PASS;
}

static int test_errors(void)
{
    struct rusage usage;
    pid_t pid;

    TEST_ASSERT_EQ(getrusage(7, &usage), -1, "nobody");
    TEST_ASSERT_EQ(errno, EINVAL, "EINVAL");
    TEST_ASSERT_EQ(getrusage(RUSAGE_SELF, (struct rusage *)8), -1, "a bad pointer");
    TEST_ASSERT_EQ(errno, EFAULT, "EFAULT");
    pid = fork();
    if (pid == 0)
        _exit(3);
    TEST_ASSERT_EQ(wait4(pid, NULL, 0, (struct rusage *)8), -1, "wait4 with one");
    TEST_ASSERT_EQ(errno, EFAULT, "EFAULT");
    TEST_ASSERT_EQ(waitpid(pid, NULL, 0), pid, "the child is not lost");
    return TEST_PASS;
}

static int test_sysconf(void)
{
    TEST_ASSERT_EQ(sysconf(_SC_CLK_TCK), 100, "ticks");
    TEST_ASSERT_GE(sysconf(_SC_NPROCESSORS_ONLN), 1, "processors");
    TEST_ASSERT_GT(sysconf(_SC_PHYS_PAGES), sysconf(_SC_AVPHYS_PAGES), "memory");
    TEST_ASSERT_GE(sysconf(_SC_OPEN_MAX), 20, "files");
    errno = 0;
    TEST_ASSERT_EQ(sysconf(-5), -1, "no such name");
    TEST_ASSERT_EQ(errno, EINVAL, "EINVAL");
    TEST_ASSERT_EQ(pathconf("/", _PC_NAME_MAX), 255, "names");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "sleep_is_free", test_sleep_is_free, false },
    { "computing_counts", test_computing_counts, false },
    { "user_and_system", test_user_and_system, false },
    { "monotonic", test_monotonic, false },
    { "ended_thread_counts", test_ended_thread_counts, false },
    { "children", test_children, false },
    { "faults", test_faults, false },
    { "memory_peak", test_memory_peak, false },
    { "errors", test_errors, false },
    { "sysconf", test_sysconf, false },
};

struct test_suite test_usage = {
    .name = "Use of Resources",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
