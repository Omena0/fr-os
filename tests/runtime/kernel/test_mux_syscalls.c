/*
 * test_mux_syscalls.c - I/O multiplexing syscall tests.
 *
 * select(2), ppoll(2) and the epoll(2) family: SYS_select (92),
 * SYS_ppoll (93), SYS_epoll_create1/ctl/wait (94-96). Plain poll(2) is
 * covered by the IPC suite, which lives with the pipe machinery.
 */

#include "test_framework.h"
#include <unistd.h>
#include <string.h>
#include <errno.h>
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
    register long r10 asm("r10") = a4;
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall5(long n, long a1, long a2, long a3, long a4, long a5) {
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return ret;
}

#define EINVAL  22
#define EBADF   9
#define EEXIST  17
#define ENOENT  2

static int test_select_pipe_ready(void) {
    int p[2];
    fd_set rfds;
    struct timeval tv;

    TEST_ASSERT_EQ(syscall1(SYS_pipe, (long)p), 0, "pipe should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_write, p[1], (long)"y", 1), 1,
                   "writing one byte should succeed");

    FD_ZERO(&rfds);
    FD_SET(p[0], &rfds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    TEST_ASSERT(syscall5(SYS_select, p[0] + 1, (long)&rfds, 0, 0, (long)&tv) == 1,
                "select should report the pipe readable");
    TEST_ASSERT(FD_ISSET(p[0], &rfds), "the read fd should stay set");

    syscall1(SYS_close, p[0]);
    syscall1(SYS_close, p[1]);
    return TEST_PASS;
}

static int test_select_timeout_zero(void) {
    int p[2];
    fd_set rfds;
    struct timeval tv;

    TEST_ASSERT_EQ(syscall1(SYS_pipe, (long)p), 0, "pipe should succeed");

    FD_ZERO(&rfds);
    FD_SET(p[0], &rfds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    TEST_ASSERT_EQ(syscall5(SYS_select, p[0] + 1, (long)&rfds, 0, 0, (long)&tv), 0,
                   "select with nothing ready and time 0 returns 0");
    TEST_ASSERT(!FD_ISSET(p[0], &rfds), "the read fd should be cleared");

    syscall1(SYS_close, p[0]);
    syscall1(SYS_close, p[1]);
    return TEST_PASS;
}

static int test_select_bad_fd_nval(void) {
    fd_set rfds;
    struct timeval tv;

    FD_ZERO(&rfds);
    FD_SET(999, &rfds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    TEST_ASSERT(syscall5(SYS_select, 1000, (long)&rfds, 0, 0, (long)&tv) == 1,
                "select reports an invalid fd as ready");
    TEST_ASSERT(FD_ISSET(999, &rfds), "the invalid fd stays set (error readiness)");
    return TEST_PASS;
}

static int test_ppoll_pipe_ready(void) {
    int p[2];
    struct pollfd pf;
    struct timespec ts;

    TEST_ASSERT_EQ(syscall1(SYS_pipe, (long)p), 0, "pipe should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_write, p[1], (long)"x", 1), 1,
                   "writing one byte should succeed");

    pf.fd = p[0];
    pf.events = POLLIN;
    pf.revents = 0;
    memset(&ts, 0, sizeof(ts));
    TEST_ASSERT_EQ(syscall5(SYS_ppoll, (long)&pf, 1, (long)&ts, 0, 0), 1,
                   "ppoll should report the pipe readable");
    TEST_ASSERT(pf.revents & POLLIN, "POLLIN should be set");

    syscall1(SYS_close, p[0]);
    syscall1(SYS_close, p[1]);
    return TEST_PASS;
}

static int test_ppoll_timeout_waits(void) {
    int p[2];
    struct pollfd pf;
    struct timespec ts;

    TEST_ASSERT_EQ(syscall1(SYS_pipe, (long)p), 0, "pipe should succeed");
    pf.fd = p[0];
    pf.events = POLLIN;
    pf.revents = 0;
    ts.tv_sec = 0;
    ts.tv_nsec = 10000000;      /* 10 ms */
    TEST_ASSERT_EQ(syscall5(SYS_ppoll, (long)&pf, 1, (long)&ts, 0, 0), 0,
                   "ppoll of an empty pipe times out");
    syscall1(SYS_close, p[0]);
    syscall1(SYS_close, p[1]);
    return TEST_PASS;
}

static int test_epoll_pipe_wakeup(void) {
    int p[2];
    long epfd, rc;
    struct epoll_event ev, out[2];

    TEST_ASSERT_EQ(syscall1(SYS_pipe, (long)p), 0, "pipe should succeed");
    epfd = syscall1(SYS_epoll_create1, 0);
    TEST_ASSERT(epfd >= 0, "epoll_create1 should succeed");
    if (epfd < 0) {
        syscall1(SYS_close, p[0]);
        syscall1(SYS_close, p[1]);
        return TEST_PASS;
    }

    ev.events = EPOLLIN;
    ev.data = 12345;
    TEST_ASSERT_EQ(syscall4(SYS_epoll_ctl, epfd, EPOLL_CTL_ADD, p[0], (long)&ev), 0,
                   "epoll_ctl ADD should succeed");

    /* Nothing ready: a zero timeout returns immediately with no events. */
    memset(out, 0, sizeof(out));
    TEST_ASSERT_EQ(syscall4(SYS_epoll_wait, epfd, (long)out, 2, 0), 0,
                   "epoll_wait on an empty pipe returns 0");

    /* Write: the next wait must report the read end. */
    TEST_ASSERT_EQ(syscall3(SYS_write, p[1], (long)"z", 1), 1,
                   "writing one byte should succeed");
    memset(out, 0, sizeof(out));
    rc = syscall4(SYS_epoll_wait, epfd, (long)out, 2, 100);
    TEST_ASSERT_EQ(rc, 1, "epoll_wait should report the ready fd");
    TEST_ASSERT(out[0].events & EPOLLIN, "EPOLLIN should be set");
    TEST_ASSERT_EQ(out[0].data, 12345, "the caller's data word should roundtrip");

    /* Deleting the interest stops further reports. */
    TEST_ASSERT_EQ(syscall4(SYS_epoll_ctl, epfd, EPOLL_CTL_DEL, p[0], 0), 0,
                   "epoll_ctl DEL should succeed");
    memset(out, 0, sizeof(out));
    TEST_ASSERT_EQ(syscall4(SYS_epoll_wait, epfd, (long)out, 2, 0), 0,
                   "epoll_wait after DEL reports nothing");

    syscall1(SYS_close, epfd);
    syscall1(SYS_close, p[0]);
    syscall1(SYS_close, p[1]);
    return TEST_PASS;
}

static int test_epoll_ctl_errors(void) {
    long epfd = syscall1(SYS_epoll_create1, 0);

    TEST_ASSERT(epfd >= 0, "epoll_create1 should succeed");
    if (epfd < 0)
        return TEST_PASS;

    /* MOD and DEL on a descriptor never added: ENOENT. */
    struct epoll_event ev;

    memset(&ev, 0, sizeof(ev));
    TEST_ASSERT_EQ(syscall4(SYS_epoll_ctl, epfd, EPOLL_CTL_MOD, 10, (long)&ev),
                   -ENOENT, "MOD on an unknown fd is ENOENT");
    TEST_ASSERT_EQ(syscall4(SYS_epoll_ctl, epfd, EPOLL_CTL_DEL, 10, 0),
                   -ENOENT, "DEL on an unknown fd is ENOENT");
    /* A bad epoll fd is EBADF. */
    TEST_ASSERT_EQ(syscall4(SYS_epoll_ctl, 999, EPOLL_CTL_ADD, 10, (long)&ev),
                   -EBADF, "a bad epoll fd is EBADF");

    syscall1(SYS_close, epfd);
    return TEST_PASS;
}

static int test_eventfd_write_read(void) {
    /* eventfd starts at 0; write adds, read drains the whole count. Use the
     * nonblocking flag so a bare read cannot hang the suite. */
    uint64_t val = 5;
    uint64_t got = 0;
    long efd = syscall2(SYS_eventfd2, EFD_NONBLOCK, 0);

    TEST_ASSERT(efd >= 0, "eventfd2(EFD_NONBLOCK,0) should succeed");
    if (efd < 0)
        return TEST_PASS;

    /* Empty + nonblocking: EAGAIN. */
    long n = syscall3(SYS_read, efd, (long)&got, sizeof(got));
    TEST_ASSERT_EQ(n, -11, "reading an empty eventfd returns EAGAIN (-11)");

    /* Write 5, poll says readable, read drains exactly 5 and zeroes. */
    TEST_ASSERT_EQ(syscall3(SYS_write, efd, (long)&val, sizeof(val)), 8,
                   "writing 8 bytes to an eventfd should succeed");
    got = 0;
    n = syscall3(SYS_read, efd, (long)&got, sizeof(got));
    TEST_ASSERT_EQ(n, 8, "reading the eventfd returns 8 bytes");
    TEST_ASSERT_EQ(got, 5, "the drained value is what was written");

    /* Polled readiness works like a pipe. */
    val = 7;
    TEST_ASSERT_EQ(syscall3(SYS_write, efd, (long)&val, sizeof(val)), 8,
                   "a second write should succeed");
    struct pollfd pf;

    pf.fd = efd;
    pf.events = POLLIN;
    pf.revents = 0;
    TEST_ASSERT_EQ(syscall3(SYS_poll, (long)&pf, 1, 0), 1,
                   "poll should report the eventfd readable");
    TEST_ASSERT(pf.revents & POLLIN, "POLLIN should be set");

    /* Too-small buffer is EINVAL, not a hang. */
    TEST_ASSERT_EQ(syscall3(SYS_read, efd, (long)&got, 4), -22,
                   "reading with a <8 byte buffer is EINVAL (-22)");
    syscall1(SYS_close, efd);
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

struct test_suite test_mux_syscalls = {
    .name = "Mux Syscalls",
    .cases = (struct test_case[]) {
        { "select_pipe_ready", test_select_pipe_ready, false },
        { "select_timeout_zero", test_select_timeout_zero, false },
        { "select_bad_fd_nval", test_select_bad_fd_nval, false },
        { "ppoll_pipe_ready", test_ppoll_pipe_ready, false },
        { "ppoll_timeout_waits", test_ppoll_timeout_waits, false },
        { "epoll_pipe_wakeup", test_epoll_pipe_wakeup, false },
        { "epoll_ctl_errors", test_epoll_ctl_errors, false },
        { "eventfd_write_read", test_eventfd_write_read, false },
    },
    .num_cases = 8,
};