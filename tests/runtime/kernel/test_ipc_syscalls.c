/*
 * test_ipc_syscalls.c - IPC syscall tests
 *
 * Tests for syscalls 128-139: pipe, pipe2, futex, ...
 */

#include "test_framework.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <uapi/syscall.h>

static inline long syscall1(long n, long a1) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall2(long n, long a1, long a2) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall3(long n, long a1, long a2, long a3) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall4(long n, long a1, long a2, long a3, long a4) {
    long ret;
    register long r10 asm("r10") = a4;
    asm volatile("syscall" : "=a"(ret)
                 : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                 : "rcx", "r11", "memory");
    return ret;
}

/* errno values */
#define ENOMEM      12
#define EFAULT      14
#define EINVAL      22
#define EMFILE      24
#define ENFILE      23
#define EINTR       4
#define EAGAIN      11
#define EPIPE       32

/* ===== pipe ===== */

static int test_pipe_basic(void) {
    int fds[2];
    long ret = syscall2(SYS_pipe, (long)fds, 0);
    TEST_ASSERT_EQ(ret, 0, "pipe should succeed");
    TEST_ASSERT(fds[0] >= 0 && fds[1] >= 0, "both fds should be valid");
    
    /* Test they're readable/writable */
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

static int test_pipe_invalid_fds_ptr(void) {
    /* Pass a NULL fds pointer - kernel must reject with EFAULT.
     * NOTE: SYS_pipe takes only (int fds[2]); the second syscall
     * arg is ignored by the kernel, so passing NULL/0 exercises the
     * same user_range_ok() EFAULT path that a bad userspace pointer
     * triggers. */
    long ret = syscall2(SYS_pipe, (long)NULL, 0);
    TEST_ASSERT_EQ(ret, -EFAULT, "pipe with NULL fds should return EFAULT");
    return TEST_PASS;
}

static int test_pipe_read_write(void) {
    int fds[2];
    long ret = syscall2(SYS_pipe, (long)fds, 0);
    TEST_ASSERT_EQ(ret, 0, "pipe should succeed");
    
    const char *msg = "hello\n";
    ssize_t wret = syscall3(SYS_write, fds[1], (long)msg, 6);
    TEST_ASSERT_EQ(wret, 6, "pipe write should succeed");
    
    char buf[10];
    ssize_t rret = syscall3(SYS_read, fds[0], (long)buf, sizeof(buf));
    TEST_ASSERT_EQ(rret, 6, "pipe read should return same data");
    TEST_ASSERT_EQ(memcmp(buf, msg, 6), 0, "pipe data should match");
    
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

/*
 * Two readers must both remain registered while an empty pipe is waiting for
 * data. A child process bounds the test: the old single-waiter implementation
 * could strand one reader forever, so the parent kills/reaps a timed-out child.
 */
static int pipe_multi_read_fd;
static volatile uint32_t pipe_multi_started;
static volatile long pipe_multi_read_result[2];
static volatile char pipe_multi_read_data[2];

static void *pipe_multi_reader(void *arg)
{
    uintptr_t index = (uintptr_t)arg;

    __atomic_add_fetch(&pipe_multi_started, 1, __ATOMIC_RELEASE);
    pipe_multi_read_result[index] =
        syscall3(SYS_read, pipe_multi_read_fd,
                 (long)&pipe_multi_read_data[index], 1);
    return (void *)(uintptr_t)pipe_multi_read_result[index];
}

static void pipe_multi_child_exit(int code)
{
    (void)syscall1(SYS_exit_group, code);
    __builtin_unreachable();
}

static int test_pipe_multiple_blocked_readers(void)
{
    int fds[2];
    long pid;
    long waited = 0;
    int status = 0;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0,
                   "pipe should succeed");

    pid = syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should succeed");
    if (pid == 0) {
        pthread_t readers[2];
        void *results[2] = { NULL, NULL };
        const char bytes[2] = { 'a', 'b' };
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 10000000 };

        pipe_multi_read_fd = fds[0];
        pipe_multi_started = 0;
        pipe_multi_read_result[0] = pipe_multi_read_result[1] = -1;
        pipe_multi_read_data[0] = pipe_multi_read_data[1] = 0;

        if (pthread_create(&readers[0], NULL, pipe_multi_reader,
                           (void *)(uintptr_t)0) != 0)
            pipe_multi_child_exit(10);
        if (pthread_create(&readers[1], NULL, pipe_multi_reader,
                           (void *)(uintptr_t)1) != 0)
            pipe_multi_child_exit(11);

        for (int i = 0; i < 32 && __atomic_load_n(&pipe_multi_started,
                                                   __ATOMIC_ACQUIRE) != 2; i++)
            (void)syscall1(SYS_sched_yield, 0);
        if (__atomic_load_n(&pipe_multi_started, __ATOMIC_ACQUIRE) != 2)
            pipe_multi_child_exit(12);

        /* Give both workers time to enter read() and join the empty-pipe queue. */
        (void)syscall2(SYS_nanosleep, (long)&delay, 0);

        if (syscall3(SYS_write, fds[1], (long)&bytes[0], 1) != 1)
            pipe_multi_child_exit(13);
        if (syscall3(SYS_write, fds[1], (long)&bytes[1], 1) != 1)
            pipe_multi_child_exit(14);

        if (pthread_join(readers[0], &results[0]) != 0 ||
            pthread_join(readers[1], &results[1]) != 0)
            pipe_multi_child_exit(15);
        if (pipe_multi_read_result[0] != 1 ||
            pipe_multi_read_result[1] != 1 ||
            pipe_multi_read_data[0] == pipe_multi_read_data[1] ||
            (pipe_multi_read_data[0] != 'a' &&
             pipe_multi_read_data[0] != 'b') ||
            (pipe_multi_read_data[1] != 'a' &&
             pipe_multi_read_data[1] != 'b'))
            pipe_multi_child_exit(16);

        (void)syscall1(SYS_close, fds[0]);
        (void)syscall1(SYS_close, fds[1]);
        pipe_multi_child_exit(0);
    }

    (void)syscall1(SYS_close, fds[0]);
    (void)syscall1(SYS_close, fds[1]);

    /* wait4(WNOHANG) avoids making a broken wait queue hang the whole suite. */
    for (int i = 0; i < 100; i++) {
        waited = syscall4(SYS_wait4, pid, (long)&status, 1, 0);
        if (waited == pid)
            break;
        if (waited < 0)
            break;
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 10000000 };
        (void)syscall2(SYS_nanosleep, (long)&delay, 0);
    }

    if (waited != pid) {
        (void)syscall2(SYS_kill, pid, 9);
        (void)syscall4(SYS_wait4, pid, (long)&status, 0, 0);
        TEST_ASSERT(false, "all blocked pipe readers should wake after writes");
    }
    TEST_ASSERT_EQ(status, 0, "pipe reader child should exit successfully");
    return TEST_PASS;
}

/* ===== futex ===== */

static int test_futex_basic(void) {
    /* FUTEX_WAKE on a futex whose value is not the expected one is a
     * non-blocking operation: it wakes waiters (here, none) and returns
     * the number woken. This exercises the syscall without the risk of
     * blocking the test harness forever, which a FUTEX_WAIT with no
     * timeout would carry. */
    int val = 0;
    long ret = syscall3(SYS_futex, (long)&val, FUTEX_WAKE, 1);
    TEST_ASSERT(ret == 0, "futex wake on uncontended word should return 0");
    return TEST_PASS;
}

static int test_futex_invalid_addr(void) {
    /* Test futex with an unmapped address. FUTEX_WAKE is non-blocking, so
     * the kernel must reject the bad pointer without the test hanging. */
    long ret = syscall3(SYS_futex, 0x1000, FUTEX_WAKE, 1);
    TEST_ASSERT(ret == -EFAULT || ret == -EINVAL,
            "futex with invalid address should return EFAULT/EINVAL");
    return TEST_PASS;
}

static int test_poll_pipe_ready(void) {
    int fds[2];
    struct pollfd pfd;
    char byte = 'x';

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_write, fds[1], (long)&byte, 1), 1, "pipe write should succeed");
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pfd, 1, 0), 1, "poll should report the readable end ready");
    TEST_ASSERT((pfd.revents & POLLIN) != 0, "revents should contain POLLIN");
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

static int test_poll_empty_timeout(void) {
    int fds[2];
    struct pollfd pfd;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 1;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pfd, 1, 0), 0, "poll of an empty pipe should time out at once");
    TEST_ASSERT_EQ(pfd.revents, 0, "revents should be cleared on timeout");
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

static int test_poll_write_end_ready(void) {
    int fds[2];
    struct pollfd pfd;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    pfd.fd = fds[1];
    pfd.events = POLLOUT;
    pfd.revents = 0;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pfd, 1, 0), 1, "poll should report the write end ready");
    TEST_ASSERT((pfd.revents & POLLOUT) != 0, "revents should contain POLLOUT");
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

static int test_poll_bad_fd_nval(void) {
    struct pollfd pfd;

    pfd.fd = 999;
    pfd.events = POLLIN;
    pfd.revents = 0;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pfd, 1, 0), 1, "poll should count an invalid descriptor as ready");
    TEST_ASSERT((pfd.revents & POLLNVAL) != 0, "revents should contain POLLNVAL");
    return TEST_PASS;
}

static int test_poll_pipe_eof(void) {
    int fds[2];
    struct pollfd pfd;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    syscall1(SYS_close, fds[1]);
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    TEST_ASSERT(syscall3(SYS_poll, (long)&pfd, 1, 0) == 1, "a closed write end should make the read end ready");
    TEST_ASSERT((pfd.revents & POLLHUP) != 0, "revents should contain POLLHUP");
    syscall1(SYS_close, fds[0]);
    return TEST_PASS;
}

static int test_poll_timeout_waits(void) {
    int fds[2];
    struct pollfd pfd;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pfd, 1, 10), 0, "a 10 ms poll of an empty pipe should return 0");
    syscall1(SYS_close, fds[0]);
    syscall1(SYS_close, fds[1]);
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

/* Without a reader a write fails and raises SIGPIPE, even with room left. */
static int test_pipe_closed_reader(void)
{
    int fds[2];
    int status;
    int pid;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    close(fds[0]);

    signal(SIGPIPE, SIG_IGN);
    long ret = syscall3(SYS_write, fds[1], (long)"x", 1);
    signal(SIGPIPE, SIG_DFL);
    TEST_ASSERT_EQ(ret, -EPIPE, "the write fails with EPIPE");

    pid = fork();
    if (pid == 0) {
        write(fds[1], "x", 1);
        _exit(0);
    }
    waitpid(pid, &status, 0);
    close(fds[1]);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE,
                "SIGPIPE ends a program that does not handle it");
    return TEST_PASS;
}

/* A read takes what is there. A write of up to 4096 bytes is all or nothing. */
static int test_pipe_nonblocking(void)
{
    static char block[8192];
    int fds[2];
    long total = 0;
    long ret;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    fcntl(fds[1], F_SETFL, O_NONBLOCK);

    syscall3(SYS_write, fds[1], (long)block, 4096);
    TEST_ASSERT_EQ(syscall3(SYS_read, fds[0], (long)block, 8192), 4096,
                   "a large read returns the bytes that are there");
    TEST_ASSERT_EQ(syscall3(SYS_read, fds[0], (long)block, 1), -EAGAIN,
                   "an empty pipe would block");

    while ((ret = syscall3(SYS_write, fds[1], (long)block, 4096)) > 0)
        total += ret;
    TEST_ASSERT_EQ(ret, -EAGAIN, "a full pipe would block");
    TEST_ASSERT_EQ(total, 65536, "after 64 KiB");
    syscall3(SYS_read, fds[0], (long)block, 100);
    TEST_ASSERT_EQ(syscall3(SYS_write, fds[1], (long)block, 200), -EAGAIN,
                   "a small write is not split");
    TEST_ASSERT_EQ(syscall3(SYS_write, fds[1], (long)block, 100), 100,
                   "and succeeds when it fits");
    close(fds[0]);
    close(fds[1]);
    return TEST_PASS;
}

static void on_pipe_signal(int sig)
{
    (void)sig;
}

/* What a signal does to a reader that waits: SIGKILL ends it, a handler makes
 * the read fail with EINTR, and with SA_RESTART or a stop it goes on. */
static int test_pipe_signals(void)
{
    struct timespec nap = { 0, 50000000 };
    struct sigaction act = { 0 };
    int status, pid, fds[2];
    char c = 0;

    TEST_ASSERT_EQ(syscall2(SYS_pipe, (long)fds, 0), 0, "pipe should succeed");
    act.sa_handler = on_pipe_signal;

    for (int restart = 0; restart < 2; restart++) {
        act.sa_flags = restart ? SA_RESTART : 0;
        pid = fork();
        if (pid == 0) {
            sigaction(SIGUSR1, &act, NULL);
            long ret = syscall3(SYS_read, fds[0], (long)&c, 1);
            _exit(ret == (restart ? 1 : -EINTR) ? 0 : 1);
        }
        nanosleep(&nap, NULL);
        kill(pid, SIGUSR1);
        nanosleep(&nap, NULL);
        if (restart) {
            kill(pid, SIGSTOP);
            nanosleep(&nap, NULL);
            kill(pid, SIGCONT);
            nanosleep(&nap, NULL);
            write(fds[1], "x", 1);
        }
        waitpid(pid, &status, 0);
        TEST_ASSERT_EQ(status, 0, restart ? "the read is restarted"
                                          : "the read fails with EINTR");
    }

    pid = fork();
    if (pid == 0) {
        syscall3(SYS_read, fds[0], (long)&c, 1);
        _exit(0);
    }
    nanosleep(&nap, NULL);
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status), "a waiting reader can be killed");

    /* The dead reader must not have stayed in the queue. */
    write(fds[1], "y", 1);
    TEST_ASSERT_EQ(read(fds[0], &c, 1), 1, "the pipe still works");
    TEST_ASSERT_EQ(c, 'y', "and gives its byte to the next reader");
    close(fds[0]);
    close(fds[1]);
    return TEST_PASS;
}

/* Audio data crosses the user boundary like any other. */
static int test_audio_write_pointers(void)
{
    static char samples[1200];
    long rc;

    TEST_ASSERT_EQ(syscall3(SYS_audio_write, 0, 16, 0), -EFAULT,
                   "a null pointer is EFAULT");
    rc = syscall3(SYS_audio_write, (long)samples, sizeof(samples), 0);
    TEST_ASSERT(rc == (long)sizeof(samples) || rc == -ENODEV,
                "a write of several pieces is taken, if there is a sound card");
    TEST_ASSERT_EQ(syscall3(SYS_audio_stop, 0, 0, 0), 0, "stop");
    return TEST_PASS;
}

static struct test_case ipc_cases[] = {
    { "pipe_closed_reader", test_pipe_closed_reader, false },
    { "pipe_nonblocking", test_pipe_nonblocking, false },
    { "pipe_signals", test_pipe_signals, false },
    { "pipe_basic", test_pipe_basic, false },
    { "pipe_invalid_fds_ptr", test_pipe_invalid_fds_ptr, false },
    { "pipe_read_write", test_pipe_read_write, false },
    { "pipe_multiple_blocked_readers", test_pipe_multiple_blocked_readers, false },
    { "futex_basic", test_futex_basic, false },
    { "futex_invalid_addr", test_futex_invalid_addr, false },
    { "poll_pipe_ready", test_poll_pipe_ready, false },
    { "poll_empty_timeout", test_poll_empty_timeout, false },
    { "poll_write_end_ready", test_poll_write_end_ready, false },
    { "poll_bad_fd_nval", test_poll_bad_fd_nval, false },
    { "poll_pipe_eof", test_poll_pipe_eof, false },
    { "poll_timeout_waits", test_poll_timeout_waits, false },
    { "audio_write_pointers", test_audio_write_pointers, false },
};

struct test_suite test_ipc_syscalls = {
    .name = "IPC Syscalls",
    .cases = ipc_cases,
    .num_cases = sizeof(ipc_cases) / sizeof(ipc_cases[0]),
};
