/*
 * test_mux_syscalls.c - waiting for descriptors: poll, select, epoll, eventfd, and
 * the signal masks that go with them.
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#define MS 1000000LL

static int64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, ms % 1000 * MS };

    nanosleep(&ts, NULL);
}

static void close_pair(int p[2])
{
    close(p[0]);
    close(p[1]);
}

/* A thread that writes to a descriptor while the test waits for it. */
struct late_write {
    pthread_t thread;
    int fd;
    int64_t written_at;
};

static void *late_writer(void *arg)
{
    struct late_write *w = arg;
    uint64_t one = 1;

    sleep_ms(30);
    w->written_at = now_ns();
    write(w->fd, &one, sizeof(one));
    return NULL;
}

static int late_write_start(struct late_write *w, int fd)
{
    w->fd = fd;
    return pthread_create(&w->thread, NULL, late_writer, w);
}

/* ===== select, pselect ===== */

static int test_select_sets(void)
{
    struct timeval zero = { 0, 0 };
    fd_set r, w;
    int p[2];

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    FD_ZERO(&r);
    FD_ZERO(&w);
    FD_SET(p[0], &r);
    FD_SET(p[1], &w);
    TEST_ASSERT_EQ(select(p[1] + 1, &r, &w, NULL, &zero), 1,
                   "an empty pipe is only writable");
    TEST_ASSERT(!FD_ISSET(p[0], &r), "the read end is cleared");
    TEST_ASSERT(FD_ISSET(p[1], &w), "the write end stays set");

    write(p[1], "y", 1);
    FD_SET(p[0], &r);
    TEST_ASSERT_EQ(select(p[1] + 1, &r, &w, NULL, &zero), 2,
                   "the result counts the bits in all sets");
    TEST_ASSERT(FD_ISSET(p[0], &r), "the read end is ready");
    close_pair(p);
    return TEST_PASS;
}

static int test_select_errors(void)
{
    struct timeval zero = { 0, 0 }, bad = { 0, 1000000 };
    fd_set r;

    FD_ZERO(&r);
    FD_SET(200, &r);
    TEST_ASSERT_EQ(select(201, &r, NULL, NULL, &zero), -1, "a closed fd fails");
    TEST_ASSERT_EQ(errno, EBADF, "with EBADF");
    TEST_ASSERT_EQ(select(FD_SETSIZE + 1, NULL, NULL, NULL, &zero), -1,
                   "too many descriptors fail");
    TEST_ASSERT_EQ(errno, EINVAL, "with EINVAL");
    TEST_ASSERT_EQ(select(0, NULL, NULL, NULL, &bad), -1, "a bad time fails");
    TEST_ASSERT_EQ(errno, EINVAL, "with EINVAL");
    return TEST_PASS;
}

static int test_no_fds_sleeps(void)
{
    struct timeval tv = { 0, 40000 };
    int64_t start = now_ns();

    TEST_ASSERT_EQ(select(0, NULL, NULL, NULL, &tv), 0, "select times out");
    TEST_ASSERT(now_ns() - start >= 40 * MS, "after the whole time");
    start = now_ns();
    TEST_ASSERT_EQ(poll(NULL, 0, 40), 0, "poll times out");
    TEST_ASSERT(now_ns() - start >= 40 * MS, "after the whole time");
    return TEST_PASS;
}

/* ===== poll, ppoll ===== */

static int test_poll_results(void)
{
    struct pollfd f[3];
    int p[2];

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    f[0] = (struct pollfd){ .fd = p[0], .events = POLLIN };
    f[1] = (struct pollfd){ .fd = -1, .events = POLLIN, .revents = 7 };
    f[2] = (struct pollfd){ .fd = 200, .events = POLLIN };
    TEST_ASSERT_EQ(poll(f, 2, 0), 0, "nothing is ready");
    TEST_ASSERT_EQ(f[1].revents, 0, "a negative fd is ignored");
    TEST_ASSERT_EQ(poll(f, 3, -1), 1, "a closed fd counts as ready");
    TEST_ASSERT_EQ(f[2].revents, POLLNVAL, "and is POLLNVAL");

    write(p[1], "x", 1);
    close(p[1]);
    TEST_ASSERT_EQ(poll(f, 1, -1), 1, "the read end is ready");
    TEST_ASSERT_EQ(f[0].revents, POLLIN | POLLHUP, "to read, and hung up");
    close(p[0]);
    return TEST_PASS;
}

static int test_poll_wakes(void)
{
    struct late_write w;
    struct pollfd f;
    int64_t start, end;
    int p[2], rc;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    f = (struct pollfd){ .fd = p[0], .events = POLLIN };
    TEST_ASSERT_EQ(late_write_start(&w, p[1]), 0, "start the writer");
    start = now_ns();
    rc = poll(&f, 1, 5000);
    end = now_ns();
    pthread_join(w.thread, NULL);
    TEST_ASSERT_EQ(rc, 1, "poll sees the write");
    TEST_ASSERT(end - start < 4000 * MS, "long before its time is up");
    TEST_ASSERT(end >= w.written_at, "and not before it");
    printf("poll woke %lld us after the write\n",
           (long long)(end - w.written_at) / 1000);

    /* The other end closing is an event too. */
    TEST_ASSERT_EQ(read(p[0], &(char[8]){ 0 }, 8), 8, "empty the pipe");
    close(p[1]);
    TEST_ASSERT_EQ(poll(&f, 1, 5000), 1, "poll sees the hangup");
    TEST_ASSERT_EQ(f.revents, POLLHUP, "as POLLHUP");
    close(p[0]);
    return TEST_PASS;
}

static int test_poll_timeout(void)
{
    struct timespec ts = { 0, 30 * MS };
    struct pollfd f;
    int64_t start;
    int p[2];

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    f = (struct pollfd){ .fd = p[0], .events = POLLIN };
    start = now_ns();
    TEST_ASSERT_EQ(ppoll(&f, 1, &ts, NULL), 0, "ppoll times out");
    TEST_ASSERT(now_ns() - start >= 30 * MS, "after the whole time");
    ts.tv_nsec = 1000000000;
    TEST_ASSERT_EQ(ppoll(&f, 1, &ts, NULL), -1, "a bad time fails");
    TEST_ASSERT_EQ(errno, EINVAL, "with EINVAL");
    close_pair(p);
    return TEST_PASS;
}

/* ===== waiting with a signal mask ===== */

static volatile sig_atomic_t handled;

static void count_signal(int sig)
{
    (void)sig;
    handled++;
}

/* A blocked signal is pending. Each call lets it in, runs its handler and ends with
 * EINTR, and the signal is blocked again afterwards. */
static int test_wait_masks(void)
{
    struct sigaction sa = { .sa_handler = count_signal }, old;
    struct epoll_event ev;
    sigset_t block, none, before, after;
    int ep = epoll_create1(0);

    sigemptyset(&none);
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigaction(SIGUSR1, &sa, &old);
    sigprocmask(SIG_BLOCK, &block, &before);

    for (int call = 0; call < 4; call++) {
        int rc;

        handled = 0;
        raise(SIGUSR1);
        TEST_ASSERT_EQ(handled, 0, "the signal is blocked");
        errno = 0;
        if (call == 0)
            rc = ppoll(NULL, 0, NULL, &none);
        else if (call == 1)
            rc = pselect(0, NULL, NULL, NULL, NULL, &none);
        else if (call == 2)
            rc = epoll_pwait(ep, &ev, 1, -1, &none);
        else
            rc = sigsuspend(&none);
        TEST_ASSERT_EQ(rc, -1, "the wait ends");
        TEST_ASSERT_EQ(errno, EINTR, "with EINTR");
        TEST_ASSERT_EQ(handled, 1, "the handler ran");
        sigprocmask(SIG_BLOCK, NULL, &after);
        TEST_ASSERT(sigismember(&after, SIGUSR1), "the mask is back");
    }

    /* The mask also goes back when the wait ends by itself. */
    TEST_ASSERT_EQ(ppoll(NULL, 0, &(struct timespec){ 0, 0 }, &none), 0,
                   "ppoll times out");
    sigprocmask(SIG_BLOCK, NULL, &after);
    TEST_ASSERT(sigismember(&after, SIGUSR1), "the mask is back");

    sigprocmask(SIG_SETMASK, &before, NULL);
    sigaction(SIGUSR1, &old, NULL);
    close(ep);
    return TEST_PASS;
}

/* ===== epoll ===== */

static int epoll_with(int fd, uint32_t events)
{
    struct epoll_event ev = { .events = events, .data.u64 = 0x1234567890ULL };
    int ep = epoll_create1(0);

    if (ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
        close(ep);
        return -1;
    }
    return ep;
}

static int test_epoll_level(void)
{
    struct epoll_event ev;
    char c;
    int p[2], ep;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    ep = epoll_with(p[0], EPOLLIN);
    TEST_ASSERT(ep >= 0, "epoll_create1 and add");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "nothing is ready");
    write(p[1], "z", 1);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1,
                       "ready for as long as there is data");
        TEST_ASSERT_EQ(ev.events, EPOLLIN, "to read");
        TEST_ASSERT_EQ(ev.data.u64, 0x1234567890ULL, "with our data");
    }
    read(p[0], &c, 1);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "not ready once empty");

    /* Data that was there before the descriptor was added counts too. */
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL), 0, "delete");
    write(p[1], "z", 1);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "a deleted fd is silent");
    ev.events = EPOLLIN;
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev), 0, "add again");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1, "ready at once");
    close(ep);
    close_pair(p);
    return TEST_PASS;
}

static int test_epoll_edge(void)
{
    struct epoll_event ev;
    int p[2], ep;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    ep = epoll_with(p[0], EPOLLIN | EPOLLET);
    TEST_ASSERT(ep >= 0, "epoll_create1 and add");
    for (int i = 0; i < 2; i++) {
        write(p[1], "z", 1);
        TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1, "each write is an event");
        TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "that is reported once");
    }

    ev.events = EPOLLIN | EPOLLONESHOT;
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev), 0, "one-shot");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1, "one event");
    write(p[1], "z", 1);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "and no more");
    ev.events = EPOLLIN | EPOLLONESHOT;
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev), 0, "arm it again");
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1, "one more event");
    close(ep);
    close_pair(p);
    return TEST_PASS;
}

static int test_epoll_wakes(void)
{
    struct epoll_event ev;
    struct late_write w;
    int64_t start, end;
    int p[2], ep, rc;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    ep = epoll_with(p[0], EPOLLIN);
    TEST_ASSERT(ep >= 0, "epoll_create1 and add");
    start = now_ns();
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 30), 0, "epoll_wait times out");
    TEST_ASSERT(now_ns() - start >= 30 * MS, "after the whole time");
    TEST_ASSERT_EQ(late_write_start(&w, p[1]), 0, "start the writer");
    rc = epoll_wait(ep, &ev, 1, 5000);
    end = now_ns();
    pthread_join(w.thread, NULL);
    TEST_ASSERT_EQ(rc, 1, "epoll_wait sees the write");
    TEST_ASSERT(end - w.written_at < 1000 * MS, "soon after it");
    printf("epoll woke %lld us after the write\n",
           (long long)(end - w.written_at) / 1000);
    close(ep);
    close_pair(p);
    return TEST_PASS;
}

/* With more ready descriptors than fit, every one gets its turn. */
static int test_epoll_fair(void)
{
    struct epoll_event ev[2];
    int fds[5], seen = 0, ep = epoll_create1(0);

    for (int i = 0; i < 5; i++) {
        fds[i] = eventfd(1, 0);
        ev[0] = (struct epoll_event){ .events = EPOLLIN, .data.u32 = i };
        TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, fds[i], &ev[0]), 0, "add");
    }
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQ(epoll_wait(ep, ev, 2, 0), 2, "two at a time");
        seen |= 1 << ev[0].data.u32 | 1 << ev[1].data.u32;
    }
    TEST_ASSERT_EQ(seen, 31, "all five were reported");
    for (int i = 0; i < 5; i++)
        close(fds[i]);
    TEST_ASSERT_EQ(epoll_wait(ep, ev, 2, 0), 0, "closed files are gone");
    close(ep);
    return TEST_PASS;
}

/* An item stays until the last descriptor of the file is closed. */
static int test_epoll_close(void)
{
    struct epoll_event ev;
    int fd = eventfd(1, 0), ep = epoll_with(fd, EPOLLIN), copy = dup(fd);

    TEST_ASSERT(ep >= 0 && copy >= 0, "setup");
    close(fd);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 1, "the file is still open");
    close(copy);
    TEST_ASSERT_EQ(epoll_wait(ep, &ev, 1, 0), 0, "now it is not");
    close(ep);
    return TEST_PASS;
}

static int test_epoll_errors(void)
{
    struct epoll_event ev = { .events = EPOLLIN };
    int efd = eventfd(0, 0), ep = epoll_create1(EPOLL_CLOEXEC);
    int file = open("/tmp/epoll-file", O_RDWR | O_CREAT, 0600);

    TEST_ASSERT_EQ(fcntl(ep, F_GETFD, 0), FD_CLOEXEC, "close-on-exec is set");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_MOD, efd, &ev) < 0 && errno == ENOENT,
                "changing an fd that was not added is ENOENT");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_DEL, efd, NULL) < 0 && errno == ENOENT,
                "so is deleting it");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_ADD, 200, &ev) < 0 && errno == EBADF,
                "a closed fd is EBADF");
    TEST_ASSERT(epoll_ctl(200, EPOLL_CTL_ADD, efd, &ev) < 0 && errno == EBADF,
                "so is a closed instance");
    TEST_ASSERT(epoll_ctl(efd, EPOLL_CTL_ADD, ep, &ev) < 0 && errno == EINVAL,
                "another kind of file as the instance is EINVAL");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_ADD, ep, &ev) < 0 && errno == EINVAL,
                "an instance cannot watch itself");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_ADD, file, &ev) < 0 && errno == EPERM,
                "a regular file is EPERM");
    TEST_ASSERT_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev), 0, "add");
    TEST_ASSERT(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev) < 0 && errno == EEXIST,
                "adding twice is EEXIST");
    TEST_ASSERT(epoll_wait(ep, &ev, 0, 0) < 0 && errno == EINVAL,
                "room for no events is EINVAL");
    close(file);
    unlink("/tmp/epoll-file");
    close(efd);
    close(ep);
    return TEST_PASS;
}

static int test_epoll_nested(void)
{
    struct epoll_event ev = { .events = EPOLLIN };
    int efd = eventfd(0, 0), inner = epoll_with(efd, EPOLLIN);
    int outer = epoll_with(inner, EPOLLIN);
    struct late_write w;
    int chain[8], added = 0;

    TEST_ASSERT(outer >= 0, "an instance can watch another");
    TEST_ASSERT(epoll_ctl(inner, EPOLL_CTL_ADD, outer, &ev) < 0 &&
                errno == ELOOP, "but not in a circle");
    TEST_ASSERT_EQ(epoll_wait(outer, &ev, 1, 0), 0, "nothing is ready");
    TEST_ASSERT_EQ(late_write_start(&w, efd), 0, "start the writer");
    TEST_ASSERT_EQ(epoll_wait(outer, &ev, 1, 5000), 1, "the event passes through");
    pthread_join(w.thread, NULL);
    eventfd_read(efd, &(eventfd_t){ 0 });
    TEST_ASSERT_EQ(epoll_wait(outer, &ev, 1, 0), 0, "and so does its end");
    close(outer);
    close(inner);
    close(efd);

    for (int i = 0; i < 8; i++)
        chain[i] = epoll_create1(0);
    ev.events = EPOLLIN;
    while (added < 7 && epoll_ctl(chain[added], EPOLL_CTL_ADD,
                                  chain[added + 1], &ev) == 0)
        added++;
    TEST_ASSERT(added >= 2 && added < 7 && errno == ELOOP,
                "the depth is limited");
    for (int i = 0; i < 8; i++)
        close(chain[i]);
    return TEST_PASS;
}

/* ===== eventfd ===== */

static int test_eventfd_counter(void)
{
    uint64_t v = ~0ULL;
    int fd = eventfd(3, EFD_NONBLOCK | EFD_CLOEXEC);
    struct pollfd f = { .fd = fd, .events = POLLIN | POLLOUT };

    TEST_ASSERT_EQ(fcntl(fd, F_GETFD, 0), FD_CLOEXEC, "close-on-exec is set");
    TEST_ASSERT_EQ(eventfd_write(fd, 4), 0, "add 4");
    TEST_ASSERT_EQ(poll(&f, 1, 0), 1, "poll");
    TEST_ASSERT_EQ(f.revents, POLLIN | POLLOUT, "readable and writable");
    TEST_ASSERT(eventfd_read(fd, &v) == 0 && v == 7, "a read takes the sum");
    TEST_ASSERT(eventfd_read(fd, &v) < 0 && errno == EAGAIN, "then it is empty");
    TEST_ASSERT_EQ(eventfd_write(fd, ~0ULL - 1), 0, "fill it");
    TEST_ASSERT(eventfd_write(fd, 1) < 0 && errno == EAGAIN, "now it is full");
    TEST_ASSERT(poll(&f, 1, 0) == 1 && f.revents == POLLIN, "and not writable");
    TEST_ASSERT(eventfd_write(fd, ~0ULL) < 0 && errno == EINVAL,
                "the highest number is not allowed");
    TEST_ASSERT(read(fd, &v, 4) < 0 && errno == EINVAL, "nor a short buffer");
    close(fd);

    fd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    TEST_ASSERT(eventfd_read(fd, &v) == 0 && v == 1, "a semaphore gives 1");
    TEST_ASSERT(eventfd_read(fd, &v) == 0 && v == 1, "twice");
    TEST_ASSERT(eventfd_read(fd, &v) < 0 && errno == EAGAIN, "and is empty");
    close(fd);
    return TEST_PASS;
}

static int test_eventfd_blocks(void)
{
    struct late_write w;
    eventfd_t v = 0;
    int fd = eventfd(0, 0);

    TEST_ASSERT_EQ(late_write_start(&w, fd), 0, "start the writer");
    TEST_ASSERT(eventfd_read(fd, &v) == 0 && v == 1, "the read waits for it");
    pthread_join(w.thread, NULL);
    close(fd);
    return TEST_PASS;
}

/* ===== pipe2, and pipes in general ===== */

static int test_pipe2_flags(void)
{
    char c;
    int p[2];

    TEST_ASSERT(pipe2(p, 0x4) < 0 && errno == EINVAL, "an unknown flag fails");
    TEST_ASSERT_EQ(pipe2(p, O_CLOEXEC | O_NONBLOCK), 0, "pipe2");
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQ(fcntl(p[i], F_GETFD, 0), FD_CLOEXEC, "close-on-exec");
        TEST_ASSERT(fcntl(p[i], F_GETFL, 0) & O_NONBLOCK, "non-blocking");
    }
    TEST_ASSERT(read(p[0], &c, 1) < 0 && errno == EAGAIN, "read does not wait");
    TEST_ASSERT(pread(p[0], &c, 1, 0) < 0 && errno == ESPIPE,
                "a pipe has no positions");
    TEST_ASSERT(pwrite(p[1], &c, 1, 0) < 0 && errno == ESPIPE, "in either end");
    close_pair(p);
    return TEST_PASS;
}

/* The ring wraps around with reads and writes of different sizes. */
static int test_pipe_wraps(void)
{
    static unsigned char out[3001], in[3001];
    unsigned char next_in = 0, next_out = 0;
    int p[2], bad = 0;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    for (int round = 0; round < 60; round++) {
        int size = 3001 - round;

        for (int i = 0; i < size; i++)
            out[i] = next_out++;
        TEST_ASSERT_EQ(write(p[1], out, size), size, "write");
        TEST_ASSERT_EQ(read(p[0], in, size), size, "read");
        for (int i = 0; i < size; i++)
            bad += in[i] != next_in++;
    }
    TEST_ASSERT_EQ(bad, 0, "the bytes come out in order");
    close_pair(p);
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

static struct test_case mux_cases[] = {
    { "select_sets", test_select_sets, false },
    { "select_errors", test_select_errors, false },
    { "no_fds_sleeps", test_no_fds_sleeps, false },
    { "poll_results", test_poll_results, false },
    { "poll_wakes", test_poll_wakes, false },
    { "poll_timeout", test_poll_timeout, false },
    { "wait_masks", test_wait_masks, false },
    { "epoll_level", test_epoll_level, false },
    { "epoll_edge", test_epoll_edge, false },
    { "epoll_wakes", test_epoll_wakes, false },
    { "epoll_fair", test_epoll_fair, false },
    { "epoll_close", test_epoll_close, false },
    { "epoll_errors", test_epoll_errors, false },
    { "epoll_nested", test_epoll_nested, false },
    { "eventfd_counter", test_eventfd_counter, false },
    { "eventfd_blocks", test_eventfd_blocks, false },
    { "pipe2_flags", test_pipe2_flags, false },
    { "pipe_wraps", test_pipe_wraps, false },
};

struct test_suite test_mux_syscalls = {
    .name = "Mux Syscalls",
    .cases = mux_cases,
    .num_cases = sizeof(mux_cases) / sizeof(mux_cases[0]),
};
