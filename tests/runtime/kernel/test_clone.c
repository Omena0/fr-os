/*
 * test_clone.c - clone, clone3, vfork and descriptors for processes.
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/pidfd.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define STACK_SIZE 65536

static char stack[STACK_SIZE] __attribute__((aligned(16)));
static volatile int shared, hits;

static void on_signal(int sig)
{
    hits += sig;
}

static int store(void *value)
{
    shared = (int)(long)value;
    return shared;
}

static int test_function(void)
{
    int status;
    pid_t pid;

    shared = 0;
    pid = clone(store, stack + STACK_SIZE, SIGCHLD, (void *)5L);
    TEST_ASSERT(pid > 0, "clone");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 5, "the function returned");
    TEST_ASSERT_EQ(shared, 0, "in its own memory");

    pid = clone(store, stack + STACK_SIZE, CLONE_VM | SIGCHLD, (void *)6L);
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(shared, 6, "in the same memory");
    TEST_ASSERT(clone(store, NULL, SIGCHLD, NULL) < 0 && errno == EINVAL, "no stack");
    TEST_ASSERT(clone(store, stack + STACK_SIZE, CLONE_THREAD | SIGCHLD, NULL) < 0 &&
                errno == EINVAL, "a thread with other memory");
    return TEST_PASS;
}

static int test_exit_signal(void)
{
    struct sigaction sa = { .sa_handler = on_signal }, old, old_child;
    int status;
    pid_t pid;

    sigaction(SIGUSR1, &sa, &old);
    sigaction(SIGCHLD, &sa, &old_child);
    hits = 0;
    pid = clone(store, stack + STACK_SIZE, SIGUSR1, (void *)1L);
    while (hits == 0)
        usleep(1000);
    TEST_ASSERT_EQ(hits, SIGUSR1, "the signal that was asked for");
    TEST_ASSERT(waitpid(pid, &status, 0) < 0 && errno == ECHILD, "not a normal child");
    TEST_ASSERT_EQ(waitpid(pid, &status, __WCLONE), pid, "but one for __WCLONE");

    hits = 0;
    pid = clone(store, stack + STACK_SIZE, 0, (void *)2L);
    TEST_ASSERT_EQ(waitpid(pid, &status, __WALL), pid, "without a signal");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 2, "the status");
    TEST_ASSERT_EQ(hits, 0, "none came");
    sigaction(SIGUSR1, &old, NULL);
    sigaction(SIGCHLD, &old_child, NULL);
    return TEST_PASS;
}

/* ===== vfork ===== */

static int sleep_and_store(void *value)
{
    usleep(50000);
    shared = (int)(long)value;
    usleep(50000);
    shared++;
    return 0;
}

static int test_vfork(void)
{
    char *arguments[] = { "true", NULL }, *none[] = { NULL };
    int status;
    pid_t pid;

    shared = 0;
    pid = vfork();
    if (pid == 0) {
        shared = 1;
        execve("/bin/true", arguments, none);
        _exit(9);
    }
    TEST_ASSERT(pid > 0, "vfork");
    TEST_ASSERT_EQ(shared, 1, "the child was first, in the same memory");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(status, 0, "execve");

    pid = vfork();
    if (pid == 0)
        _exit(7);
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 7, "without execve");
    return TEST_PASS;
}

static void alarm_soon(void)
{
    const struct itimerval soon = { .it_value = { 0, 10000 } };

    setitimer(ITIMER_REAL, &soon, NULL);
}

static int test_vfork_signals(void)
{
    struct sigaction sa = { .sa_handler = on_signal }, old;
    int status;
    pid_t pid;

    sigaction(SIGALRM, &sa, &old);
    hits = 0;
    alarm_soon();
    shared = 0;
    pid = clone(sleep_and_store, stack + STACK_SIZE, CLONE_VM | CLONE_VFORK | SIGCHLD,
                (void *)3L);
    TEST_ASSERT_EQ(shared, 4, "a signal does not end the wait");
    TEST_ASSERT_EQ(hits, SIGALRM, "and is handled after it");
    TEST_ASSERT_EQ(waitpid(pid, NULL, 0), pid, "wait");
    sigaction(SIGALRM, &old, NULL);

    /* But one that ends the process does. */
    pid = fork();
    if (pid == 0) {
        alarm_soon();
        clone(sleep_and_store, stack + STACK_SIZE, CLONE_VM | CLONE_VFORK | SIGCHLD, NULL);
        for (;;)
            pause();
    }
    usleep(20000);
    kill(pid, SIGKILL);
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "the parent can be killed");
    TEST_ASSERT_EQ(WTERMSIG(status), SIGKILL, "at once");
    return TEST_PASS;
}

/* ===== clone3 ===== */

static long clone3(struct clone_args *args, size_t size)
{
    return syscall(SYS_clone3, args, size);
}

static int test_clone3(void)
{
    struct { struct clone_args known; long more; } args = { 0 };
    struct sigaction sa = { .sa_handler = on_signal }, old, now;
    struct pollfd p = { .events = POLLIN };
    siginfo_t info;
    int pidfd = -1, status;
    pid_t tid = 0;
    long pid;

    args.known.flags = CLONE_PIDFD | CLONE_PARENT_SETTID | CLONE_CLEAR_SIGHAND;
    args.known.pidfd = (long)&pidfd;
    args.known.parent_tid = (long)&tid;
    args.known.exit_signal = SIGCHLD;
    sigaction(SIGUSR2, &sa, &old);
    pid = clone3(&args.known, sizeof(args));
    if (pid == 0) {
        sigaction(SIGUSR2, NULL, &now);
        _exit(now.sa_handler == SIG_DFL && fcntl(pidfd, F_GETFD) < 0 ? 4 : 1);
    }
    sigaction(SIGUSR2, &old, NULL);
    TEST_ASSERT(pid > 0 && tid == pid && pidfd >= 0, "clone3");
    TEST_ASSERT_EQ(fcntl(pidfd, F_GETFD), FD_CLOEXEC, "the descriptor is not for others");
    p.fd = pidfd;
    TEST_ASSERT_EQ(poll(&p, 1, 2000), 1, "it has ended");
    TEST_ASSERT_EQ(waitid(P_PIDFD, pidfd, &info, WEXITED), 0, "wait with the descriptor");
    TEST_ASSERT(info.si_pid == pid && info.si_status == 4, "no handler, and no descriptor");
    close(pidfd);

    args.known = (struct clone_args){ .exit_signal = SIGCHLD };
    args.more = 1;
    TEST_ASSERT(clone3(&args.known, sizeof(args)) < 0 && errno == E2BIG, "unknown settings");
    TEST_ASSERT(clone3(&args.known, 32) < 0 && errno == EINVAL, "too few");
    args.known.flags = SIGCHLD;
    TEST_ASSERT(clone3(&args.known, sizeof(args.known)) < 0 && errno == EINVAL,
                "a signal in the flags");
    args.known = (struct clone_args){ .stack = (long)stack };
    TEST_ASSERT(clone3(&args.known, sizeof(args.known)) < 0 && errno == EINVAL,
                "a stack without a size");
    pid = clone3(&(struct clone_args){ .exit_signal = SIGCHLD }, CLONE_ARGS_SIZE_VER0);
    if (pid == 0)
        _exit(3);
    TEST_ASSERT_EQ(waitpid((pid_t)pid, &status, 0), pid, "the oldest size");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 3, "the status");
    return TEST_PASS;
}

/* ===== pidfd ===== */

static int test_pidfd(void)
{
    struct sigaction sa = { .sa_handler = on_signal }, old;
    struct pollfd p = { .events = POLLIN };
    int pipes[2], fd, other, status;
    char text[4] = "";
    siginfo_t info;
    pid_t pid;

    TEST_ASSERT(pidfd_open(-1, 0) < 0 && errno == EINVAL, "a bad id");
    TEST_ASSERT(pidfd_open(999999, 0) < 0 && errno == ESRCH, "nobody");
    TEST_ASSERT_EQ(pipe(pipes), 0, "pipe");
    pid = fork();
    if (pid == 0) {
        for (;;)
            pause();
    }
    fd = pidfd_open(pid, PIDFD_NONBLOCK);
    TEST_ASSERT(fd >= 0, "pidfd_open");
    p.fd = fd;
    TEST_ASSERT_EQ(poll(&p, 1, 0), 0, "it runs");
    TEST_ASSERT(waitid(P_PIDFD, fd, &info, WEXITED) < 0 && errno == EAGAIN, "PIDFD_NONBLOCK");
    TEST_ASSERT(read(fd, text, 1) < 0 && errno == EINVAL, "there is nothing to read");

    /* The child still has the end of the pipe that is closed here. */
    close(pipes[1]);
    other = pidfd_getfd(fd, pipes[1], 0);
    TEST_ASSERT(other >= 0 && write(other, "ab", 2) == 2, "a descriptor of the child");
    TEST_ASSERT(read(pipes[0], text, 2) == 2 && !strcmp(text, "ab"), "it is the pipe");
    close(other);
    TEST_ASSERT(pidfd_getfd(fd, 200, 0) < 0 && errno == EBADF, "one that it has not");
    TEST_ASSERT(pidfd_getfd(pipes[0], 0, 0) < 0 && errno == EBADF, "not a pidfd");

    TEST_ASSERT_EQ(pidfd_send_signal(fd, 0, NULL, 0), 0, "it is there");
    TEST_ASSERT(pidfd_send_signal(fd, 999, NULL, 0) < 0 && errno == EINVAL, "a bad signal");
    TEST_ASSERT_EQ(pidfd_send_signal(fd, SIGTERM, NULL, 0), 0, "end it");
    TEST_ASSERT_EQ(poll(&p, 1, 2000), 1, "it has ended");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(WTERMSIG(status), SIGTERM, "by the signal");
    TEST_ASSERT(pidfd_send_signal(fd, SIGTERM, NULL, 0) < 0 && errno == ESRCH, "gone");
    TEST_ASSERT(pidfd_getfd(fd, 0, 0) < 0 && errno == ESRCH, "gone for this too");
    close(fd);
    close(pipes[0]);

    sigaction(SIGUSR1, &sa, &old);
    hits = 0;
    fd = pidfd_open(getpid(), 0);
    memset(&info, 0, sizeof(info));
    info.si_code = SI_QUEUE;
    TEST_ASSERT_EQ(pidfd_send_signal(fd, SIGUSR1, &info, 0), 0, "to itself");
    TEST_ASSERT_EQ(hits, SIGUSR1, "it came");
    close(fd);
    sigaction(SIGUSR1, &old, NULL);
    return TEST_PASS;
}

static struct test_case clone_cases[] = {
    { "clone_function", test_function, false },
    { "clone_exit_signal", test_exit_signal, false },
    { "vfork", test_vfork, false },
    { "vfork_signals", test_vfork_signals, false },
    { "clone3", test_clone3, false },
    { "pidfd", test_pidfd, false },
};

struct test_suite test_clone = {
    .name = "Clone",
    .cases = clone_cases,
    .num_cases = sizeof(clone_cases) / sizeof(clone_cases[0]),
};
