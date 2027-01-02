/*
 * test_timers.c - timers and taking signals without a handler: clock_nanosleep,
 * timerfd, alarm, setitimer, timer_create, sigtimedwait and signalfd.
 *
 * The tests check that timers are never early, and only loosely that they are not late,
 * because the host decides when the guest runs.
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define MS 1000000LL

static int64_t clock_ns(clockid_t clock)
{
    struct timespec ts;

    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int64_t now_ns(void)
{
    return clock_ns(CLOCK_MONOTONIC);
}

static struct timespec to_timespec(int64_t ns)
{
    return (struct timespec){ ns / 1000000000, ns % 1000000000 };
}

static struct itimerspec to_itimerspec(int64_t value, int64_t interval)
{
    return (struct itimerspec){ to_timespec(interval), to_timespec(value) };
}

/* ===== signals of the tests ===== */

static volatile sig_atomic_t hits;
static siginfo_t last;

static void on_signal(int sig, siginfo_t *info, void *context)
{
    (void)sig;
    (void)context;
    hits++;
    last = *info;
}

static struct sigaction old_action;
static sigset_t old_mask;

/* Handle `sig` with on_signal(), or block it. */
static sigset_t catch_signal(int sig, int blocked)
{
    struct sigaction sa = { .sa_sigaction = on_signal, .sa_flags = SA_SIGINFO };
    sigset_t set;

    hits = 0;
    sigemptyset(&set);
    sigaddset(&set, sig);
    sigaction(sig, &sa, &old_action);
    sigprocmask(blocked ? SIG_BLOCK : SIG_UNBLOCK, &set, &old_mask);
    return set;
}

static void restore_signal(int sig)
{
    /* A signal that is still pending would be delivered with the old action. */
    signal(sig, SIG_IGN);
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    sigaction(sig, &old_action, NULL);
}

/* ===== clocks ===== */

static int test_clock_nanosleep(void)
{
    struct timespec ts = to_timespec(30 * MS);
    int64_t start = now_ns();

    TEST_ASSERT_EQ(clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL), 0, "sleep");
    TEST_ASSERT(now_ns() - start >= 30 * MS, "for the whole time");

    for (int i = 0; i < 2; i++) {
        clockid_t clock = i ? CLOCK_REALTIME : CLOCK_MONOTONIC;
        int64_t until = clock_ns(clock) + 30 * MS;

        ts = to_timespec(until);
        TEST_ASSERT_EQ(clock_nanosleep(clock, TIMER_ABSTIME, &ts, NULL), 0,
                       "sleep until a time");
        TEST_ASSERT(clock_ns(clock) >= until, "it is that time");
        TEST_ASSERT(clock_ns(clock) < until + 2000 * MS, "and not much later");
        TEST_ASSERT_EQ(clock_nanosleep(clock, TIMER_ABSTIME, &ts, NULL), 0,
                       "a time in the past does not sleep");
    }
    TEST_ASSERT_EQ(clock_nanosleep(99, 0, &ts, NULL), EINVAL, "a bad clock");
    ts.tv_nsec = -1;
    TEST_ASSERT_EQ(clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL), EINVAL,
                   "a bad time");
    return TEST_PASS;
}

/* Shorter than the tick of 10 ms. The best of many shows what the kernel can do, however
 * busy the host is. */
static int test_short_sleeps(void)
{
    int64_t best = 1000 * MS;

    for (int i = 0; i < 50; i++) {
        struct timespec ts = to_timespec(MS);
        int64_t start = now_ns(), took;

        TEST_ASSERT_EQ(nanosleep(&ts, NULL), 0, "sleep");
        took = now_ns() - start;
        TEST_ASSERT(took >= MS, "for the whole time");
        if (took < best)
            best = took;
    }
    TEST_ASSERT(best < 4 * MS, "a sleep of 1 ms does not wait for the tick");
    return TEST_PASS;
}

/* ===== timerfd ===== */

static int test_timerfd_once(void)
{
    struct itimerspec its = to_itimerspec(30 * MS, 0), left;
    struct pollfd f;
    uint64_t n = 0;
    int64_t start;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);

    TEST_ASSERT(fd >= 0, "timerfd_create");
    TEST_ASSERT_EQ(fcntl(fd, F_GETFD, 0), FD_CLOEXEC, "close-on-exec is set");
    f = (struct pollfd){ .fd = fd, .events = POLLIN };
    TEST_ASSERT_EQ(poll(&f, 1, 0), 0, "a timer that does not run is not ready");

    start = now_ns();
    TEST_ASSERT_EQ(timerfd_settime(fd, 0, &its, NULL), 0, "start it");
    TEST_ASSERT_EQ(timerfd_gettime(fd, &left), 0, "timerfd_gettime");
    TEST_ASSERT(left.it_value.tv_nsec > 0 && left.it_value.tv_nsec <= 30 * MS,
                "some time is left");
    TEST_ASSERT_EQ(poll(&f, 1, 5000), 1, "poll wakes when it expires");
    TEST_ASSERT(now_ns() - start >= 30 * MS, "and not before");
    TEST_ASSERT(now_ns() - start < 3000 * MS, "nor at the end of its time");
    TEST_ASSERT(read(fd, &n, sizeof(n)) == 8 && n == 1, "it expired once");
    TEST_ASSERT_EQ(poll(&f, 1, 30), 0, "and does not again");
    timerfd_gettime(fd, &left);
    TEST_ASSERT(!left.it_value.tv_sec && !left.it_value.tv_nsec, "it stopped");

    /* A blocking read, with a time on the wall clock. */
    close(fd);
    fd = timerfd_create(CLOCK_REALTIME, 0);
    start = clock_ns(CLOCK_REALTIME) + 30 * MS;
    its = to_itimerspec(start, 0);
    TEST_ASSERT_EQ(timerfd_settime(fd, TFD_TIMER_ABSTIME, &its, NULL), 0,
                   "start it for a time");
    TEST_ASSERT(read(fd, &n, sizeof(n)) == 8 && n == 1, "the read waits");
    TEST_ASSERT(clock_ns(CLOCK_REALTIME) >= start, "until then");
    close(fd);
    return TEST_PASS;
}

static int test_timerfd_interval(void)
{
    struct itimerspec its = to_itimerspec(20 * MS, 20 * MS), old;
    struct timespec pause = to_timespec(110 * MS);
    struct epoll_event ev = { .events = EPOLLIN };
    uint64_t n = 0;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    int ep = epoll_create1(0);

    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev), 0, "watch it");
    TEST_ASSERT(read(fd, &n, sizeof(n)) < 0 && errno == EAGAIN, "not started");
    timerfd_settime(fd, 0, &its, NULL);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 5000), 1, "each expiry wakes epoll");
        TEST_ASSERT_EQ(read(fd, &n, sizeof(n)), 8, "read it");
    }
    nanosleep(&pause, NULL);
    TEST_ASSERT(read(fd, &n, sizeof(n)) == 8 && n >= 5,
                "a read counts the expiries that were missed");

    its = to_itimerspec(0, 0);
    TEST_ASSERT_EQ(timerfd_settime(fd, 0, &its, &old), 0, "stop it");
    TEST_ASSERT_EQ(old.it_interval.tv_nsec, 20 * MS, "the old setting comes back");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 50), 0, "no more expiries");

    its.it_value.tv_nsec = 1000000000;
    TEST_ASSERT(timerfd_settime(fd, 0, &its, NULL) < 0 && errno == EINVAL,
                "a bad time fails");
    TEST_ASSERT(timerfd_gettime(ep, &its) < 0 && errno == EINVAL,
                "so does another kind of file");
    TEST_ASSERT(timerfd_create(99, 0) < 0 && errno == EINVAL, "and a bad clock");

    /* Closing a timer that runs stops it. */
    its = to_itimerspec(1, 1);
    timerfd_settime(fd, 0, &its, NULL);
    close(fd);
    close(ep);
    nanosleep(&(struct timespec){ 0, 30 * MS }, NULL);
    return TEST_PASS;
}

/* ===== alarm, setitimer ===== */

static int test_alarm(void)
{
    struct itimerval v = { { 0, 20000 }, { 0, 20000 } }, left;
    int64_t start;

    catch_signal(SIGALRM, 0);
    TEST_ASSERT_EQ(alarm(100), 0, "there was no alarm");
    TEST_ASSERT_EQ(alarm(1), 100, "there is one now");
    start = now_ns();
    TEST_ASSERT(pause() == -1 && errno == EINTR, "pause waits for it");
    TEST_ASSERT(now_ns() - start >= 990 * MS, "for a second");
    TEST_ASSERT_EQ(hits, 1, "the handler ran");
    TEST_ASSERT_EQ(last.si_code, SI_KERNEL, "for a signal of the kernel");
    TEST_ASSERT_EQ(alarm(0), 0, "no alarm is left");

    hits = 0;
    TEST_ASSERT_EQ(setitimer(ITIMER_REAL, &v, NULL), 0, "setitimer");
    while (hits < 3)
        pause();
    TEST_ASSERT_EQ(getitimer(ITIMER_REAL, &left), 0, "getitimer");
    TEST_ASSERT(left.it_interval.tv_usec == 20000 && left.it_value.tv_usec > 0,
                "it goes on");
    memset(&v, 0, sizeof(v));
    TEST_ASSERT_EQ(setitimer(ITIMER_REAL, &v, NULL), 0, "stop it");
    hits = 0;
    usleep(50000);
    TEST_ASSERT_EQ(hits, 0, "it stopped");

    /* sleep() ends with the alarm, and says how much was left. */
    v.it_value.tv_usec = 20000;
    setitimer(ITIMER_REAL, &v, NULL);
    TEST_ASSERT_EQ(sleep(100), 100, "sleep is interrupted");
    restore_signal(SIGALRM);
    return TEST_PASS;
}

/* fork does not copy an alarm, execve keeps it, and it can end a process. */
static int test_alarm_processes(void)
{
    char *args[] = { "sleep", "20", NULL };
    int status = 0;
    pid_t pid;

    signal(SIGALRM, SIG_DFL);
    alarm(100);
    pid = fork();
    if (pid == 0) {
        if (alarm(1) != 0)
            _exit(1);
        execve("/bin/sleep", args, environ);
        _exit(2);
    }
    TEST_ASSERT_EQ(alarm(0), 100, "the alarm of the parent goes on");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM,
                "the alarm ended the program");
    return TEST_PASS;
}

/* ===== timer_create ===== */

static int test_posix_timer(void)
{
    struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGUSR1,
                           .sigev_value.sival_int = 77 };
    struct itimerspec its = to_itimerspec(20 * MS, 20 * MS), left;
    sigset_t set = catch_signal(SIGUSR1, 1);
    struct timespec limit = { 5, 0 };
    siginfo_t info;
    timer_t timer, none;

    TEST_ASSERT_EQ(timer_create(CLOCK_MONOTONIC, &ev, &timer), 0, "create");
    ev.sigev_notify = SIGEV_NONE;
    TEST_ASSERT_EQ(timer_create(CLOCK_REALTIME, &ev, &none), 0, "one more");
    TEST_ASSERT(timer != none, "they have different ids");
    TEST_ASSERT_EQ(timer_settime(timer, 0, &its, NULL), 0, "start it");

    TEST_ASSERT_EQ(sigtimedwait(&set, &info, &limit), SIGUSR1, "it signals");
    TEST_ASSERT_EQ(info.si_code, SI_TIMER, "as a timer");
    TEST_ASSERT_EQ(info.si_timerid, timer, "with its id");
    TEST_ASSERT_EQ(info.si_value.sival_int, 77, "and our value");

    /* The signal stays blocked for five more periods. It is pending once, and the
     * others are overruns. */
    nanosleep(&(struct timespec){ 0, 130 * MS }, NULL);
    TEST_ASSERT_EQ(sigtimedwait(&set, &info, &limit), SIGUSR1, "one signal");
    TEST_ASSERT(info.si_overrun >= 4, "with the overruns counted");
    TEST_ASSERT_EQ(timer_getoverrun(timer), info.si_overrun, "both ways");

    TEST_ASSERT(timer_gettime(timer, &left) == 0 &&
                left.it_interval.tv_nsec == 20 * MS, "timer_gettime");
    TEST_ASSERT_EQ(timer_delete(timer), 0, "delete");
    TEST_ASSERT(timer_delete(timer) < 0 && errno == EINVAL, "only once");
    TEST_ASSERT_EQ(timer_delete(none), 0, "delete the other");
    TEST_ASSERT(timer_gettime(12345, &left) < 0 && errno == EINVAL, "a bad id");
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_notify_thread_id = 1;
    TEST_ASSERT(timer_create(CLOCK_MONOTONIC, &ev, &timer) < 0 &&
                errno == EINVAL, "a thread of another process");
    restore_signal(SIGUSR1);
    return TEST_PASS;
}

static volatile int calls, call_value;
static volatile pthread_t caller;

static void on_expiry(union sigval value)
{
    caller = pthread_self();
    call_value = value.sival_int;
    __atomic_add_fetch(&calls, 1, __ATOMIC_SEQ_CST);
}

/* Wait until there were `n` calls, but not for ever. */
static int wait_for_calls(int n)
{
    for (int i = 0; i < 500 && calls < n; i++)
        usleep(10000);
    return calls >= n;
}

static int use_thread_timer(int value)
{
    struct sigevent ev = { .sigev_notify = SIGEV_THREAD, .sigev_notify_function = on_expiry,
                           .sigev_value.sival_int = value };
    struct itimerspec its = to_itimerspec(5 * MS, 5 * MS);
    timer_t timer;
    int seen;

    calls = 0;
    TEST_ASSERT_EQ(timer_create(CLOCK_MONOTONIC, &ev, &timer), 0, "create");
    usleep(20000);
    TEST_ASSERT_EQ(calls, 0, "it does not run yet");
    TEST_ASSERT_EQ(timer_settime(timer, 0, &its, NULL), 0, "start it");
    TEST_ASSERT(wait_for_calls(3), "the function is called again and again");
    TEST_ASSERT_EQ(call_value, value, "with the value");
    TEST_ASSERT(!pthread_equal(caller, pthread_self()), "in another thread");
    TEST_ASSERT_EQ(timer_delete(timer), 0, "delete");
    usleep(50000);
    seen = calls;
    usleep(50000);
    TEST_ASSERT_EQ(calls, seen, "no calls after that");
    return TEST_PASS;
}

static int test_thread_timer(void)
{
    int rc = use_thread_timer(5), status;
    pid_t pid;

    if (rc == TEST_PASS)
        rc = use_thread_timer(6);
    if (rc != TEST_PASS)
        return rc;
    pid = fork();
    if (pid == 0)
        _exit(use_thread_timer(7) != TEST_PASS);
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(status, 0, "it works in a child too");
    return TEST_PASS;
}

/* ===== sigwait, sigtimedwait ===== */

static void *send_later(void *arg)
{
    usleep(30000);
    kill(getpid(), (int)(long)arg);
    return NULL;
}

static int test_sigtimedwait(void)
{
    sigset_t set = catch_signal(SIGUSR1, 1);
    struct timespec limit = to_timespec(30 * MS);
    int64_t start = now_ns();
    siginfo_t info;
    pthread_t sender;
    int sig = 0;

    TEST_ASSERT(sigtimedwait(&set, &info, &limit) < 0 && errno == EAGAIN,
                "no signal in time");
    TEST_ASSERT(now_ns() - start >= 30 * MS, "after the whole time");

    raise(SIGUSR1);
    TEST_ASSERT_EQ(sigwait(&set, &sig), 0, "a pending signal is taken");
    TEST_ASSERT_EQ(sig, SIGUSR1, "this one");

    pthread_create(&sender, NULL, send_later, (void *)(long)SIGUSR1);
    TEST_ASSERT_EQ(sigwaitinfo(&set, &info), SIGUSR1, "a later one is waited for");
    TEST_ASSERT_EQ(info.si_pid, getpid(), "with its sender");
    pthread_join(sender, NULL);
    TEST_ASSERT_EQ(hits, 0, "no handler ran");
    restore_signal(SIGUSR1);
    return TEST_PASS;
}

/* ===== signalfd ===== */

static int test_signalfd(void)
{
    sigset_t set = catch_signal(SIGUSR1, 1), other;
    struct signalfd_siginfo si[2];
    struct epoll_event ev = { .events = EPOLLIN };
    pthread_t sender;
    int fd = signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC);
    int ep = epoll_create1(0);

    TEST_ASSERT(fd >= 0, "signalfd");
    TEST_ASSERT_EQ(fcntl(fd, F_GETFD, 0), FD_CLOEXEC, "close-on-exec is set");
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev), 0, "watch it");
    TEST_ASSERT(read(fd, si, sizeof(si)) < 0 && errno == EAGAIN, "no signal yet");

    pthread_create(&sender, NULL, send_later, (void *)(long)SIGUSR1);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 5000), 1, "a signal wakes epoll");
    pthread_join(sender, NULL);
    TEST_ASSERT_EQ(read(fd, si, sizeof(si)), (long)sizeof(si[0]), "read it");
    TEST_ASSERT_EQ(si[0].ssi_signo, SIGUSR1, "this signal");
    TEST_ASSERT_EQ(si[0].ssi_pid, (uint32_t)getpid(), "with its sender");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "now it is taken");

    /* A new mask no longer has the signal. */
    raise(SIGUSR1);
    sigemptyset(&other);
    sigaddset(&other, SIGUSR2);
    TEST_ASSERT_EQ(signalfd(fd, &other, 0), fd, "change the mask");
    TEST_ASSERT(read(fd, si, sizeof(si)) < 0 && errno == EAGAIN, "not in it");
    TEST_ASSERT_EQ(signalfd(fd, &set, 0), fd, "change it back");
    TEST_ASSERT_EQ(read(fd, si, sizeof(si)), (long)sizeof(si[0]), "still pending");

    TEST_ASSERT(read(fd, si, 8) < 0 && errno == EINVAL, "a short buffer");
    TEST_ASSERT(signalfd(ep, &set, 0) < 0 && errno == EINVAL, "a wrong file");
    TEST_ASSERT_EQ(hits, 0, "no handler ran");
    close(ep);
    close(fd);
    restore_signal(SIGUSR1);
    return TEST_PASS;
}

/* The end of a child, without a handler. */
static int test_signalfd_child(void)
{
    sigset_t set, before;
    struct signalfd_siginfo si;
    int status, fd;
    pid_t pid;

    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, &before);
    fd = signalfd(-1, &set, 0);
    pid = fork();
    if (pid == 0)
        _exit(7);
    TEST_ASSERT_EQ(read(fd, &si, sizeof(si)), (long)sizeof(si), "read waits");
    TEST_ASSERT_EQ(si.ssi_signo, SIGCHLD, "for SIGCHLD");
    TEST_ASSERT_EQ(si.ssi_pid, (uint32_t)pid, "of the child");
    TEST_ASSERT(si.ssi_code == CLD_EXITED && si.ssi_status == 7, "that exited");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "the child is still there");
    close(fd);
    sigprocmask(SIG_SETMASK, &before, NULL);
    return TEST_PASS;
}

/* ===== setitimer with CPU time ===== */

static int check_cpu_timer(int which, int sig, clockid_t clock)
{
    struct itimerval its = { { 0, 20000 }, { 0, 20000 } }, left;
    struct timespec pause = to_timespec(60 * MS);
    int64_t start, end;

    catch_signal(sig, 0);
    TEST_ASSERT_EQ(setitimer(which, &its, NULL), 0, "start it");
    nanosleep(&pause, NULL);
    TEST_ASSERT_EQ(hits, 0, "it stands still while the process sleeps");
    TEST_ASSERT_EQ(getitimer(which, &left), 0, "getitimer");
    TEST_ASSERT(left.it_interval.tv_usec == 20000 && left.it_value.tv_usec > 0 &&
                left.it_value.tv_usec <= 20000, "most of the time is left");

    start = clock_ns(clock);
    for (end = start + 2000 * MS; hits < 3 && clock_ns(clock) < end;)
        for (volatile int i = 0; i < 100000; i++)
            ;
    TEST_ASSERT(hits >= 3, "it expires again and again");
    TEST_ASSERT(clock_ns(clock) - start >= 35 * MS, "and not early");
    TEST_ASSERT_EQ(last.si_signo, sig, "the signal");

    its = (struct itimerval){ 0 };
    TEST_ASSERT_EQ(setitimer(which, &its, &left), 0, "stop it");
    TEST_ASSERT(left.it_value.tv_usec > 0, "it was running");
    TEST_ASSERT_EQ(getitimer(which, &left), 0, "getitimer");
    TEST_ASSERT(!left.it_value.tv_usec && !left.it_interval.tv_usec, "it has stopped");
    restore_signal(sig);
    return TEST_PASS;
}

static int test_cpu_timers(void)
{
    struct itimerval its = { 0 };
    int rc = check_cpu_timer(ITIMER_VIRTUAL, SIGVTALRM, CLOCK_PROCESS_CPUTIME_ID);

    if (rc == TEST_PASS)
        rc = check_cpu_timer(ITIMER_PROF, SIGPROF, CLOCK_PROCESS_CPUTIME_ID);
    if (rc != TEST_PASS)
        return rc;
    TEST_ASSERT(setitimer(3, &its, NULL) == -1 && errno == EINVAL, "no such timer");
    TEST_ASSERT(getitimer(-1, &its) == -1 && errno == EINVAL, "nor this one");
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

static struct test_case timer_cases[] = {
    { "clock_nanosleep", test_clock_nanosleep, false },
    { "short_sleeps", test_short_sleeps, false },
    { "timerfd_once", test_timerfd_once, false },
    { "timerfd_interval", test_timerfd_interval, false },
    { "alarm", test_alarm, false },
    { "alarm_processes", test_alarm_processes, false },
    { "cpu_timers", test_cpu_timers, false },
    { "posix_timer", test_posix_timer, false },
    { "thread_timer", test_thread_timer, false },
    { "sigtimedwait", test_sigtimedwait, false },
    { "signalfd", test_signalfd, false },
    { "signalfd_child", test_signalfd_child, false },
};

struct test_suite test_timers = {
    .name = "Timers",
    .cases = timer_cases,
    .num_cases = sizeof(timer_cases) / sizeof(timer_cases[0]),
};
