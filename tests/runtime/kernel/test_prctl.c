/*
 * test_prctl.c - prctl(2), and what becomes of processes whose parent ends.
 */
#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond, n) do { if (!(cond)) _exit(n); } while (0)

/* Run `body` in a child, which reports the first check that failed as its status. */
static int run_child(void (*body)(void))
{
    int status;
    pid_t pid = fork();

    if (pid == 0) {
        alarm(10);
        body();
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}

static void wait_ms(long ms)
{
    struct timespec ts = { ms / 1000, ms % 1000 * 1000000 };

    nanosleep(&ts, NULL);
}

/* --------------------------------------------------------------- names ------ */

static void *name_of_thread(void *arg)
{
    char name[16];

    prctl(PR_GET_NAME, name);
    if (strcmp(name, "main") == 0 && prctl(PR_SET_NAME, "worker") == 0)
        *(int *)arg = 1;
    return NULL;
}

static void names(void)
{
    char name[17];
    int inherited = 0;
    pthread_t thread;

    memset(name, 'x', sizeof(name));
    CHECK(prctl(PR_GET_NAME, name) == 0, 1);
    CHECK(strcmp(name, "runtime-tests") == 0, 2);       /* from execve */
    CHECK(name[15] == '\0' && name[16] == 'x', 3);      /* 16 bytes, all written */

    CHECK(prctl(PR_SET_NAME, "0123456789abcdefghi") == 0, 4);
    CHECK(prctl(PR_GET_NAME, name) == 0 && strcmp(name, "0123456789abcde") == 0, 5);
    CHECK(prctl(PR_SET_NAME, (char *)16) == -1 && errno == EFAULT, 6);
    CHECK(prctl(PR_GET_NAME, (char *)16) == -1 && errno == EFAULT, 7);

    CHECK(prctl(PR_SET_NAME, "main") == 0, 8);
    CHECK(pthread_create(&thread, NULL, name_of_thread, &inherited) == 0, 9);
    CHECK(pthread_join(thread, NULL) == 0 && inherited, 10);
    CHECK(prctl(PR_GET_NAME, name) == 0 && strcmp(name, "main") == 0, 11);
}

static int test_names(void)
{
    TEST_ASSERT_EQ(run_child(names), 0, "a thread has a name of its own");
    return TEST_PASS;
}

/* -------------------------------------------------------------- orphans ------ */

/* Fork a child that lasts until it gets a signal, and end. */
static void leave_waiting_child(int report)
{
    pid_t middle = getpid();
    pid_t pid = fork();

    if (pid == 0) {
        sigset_t set;
        siginfo_t info;
        int sig = 0;

        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        sigprocmask(SIG_BLOCK, &set, NULL);
        prctl(PR_GET_PDEATHSIG, &sig);
        if (sig || prctl(PR_SET_PDEATHSIG, SIGUSR1) < 0 ||
            prctl(PR_GET_PDEATHSIG, &sig) < 0 || sig != SIGUSR1)
            _exit(20);
        write(report, "r", 1);
        alarm(10);
        sigwaitinfo(&set, &info);
        write(report, info.si_pid == middle && getppid() != middle ? "s" : "?", 1);
        _exit(0);
    }
}

static void parent_death_signal(void)
{
    int fds[2];
    char c = 0;
    pid_t pid;

    CHECK(prctl(PR_SET_PDEATHSIG, 65) == -1 && errno == EINVAL, 1);
    CHECK(prctl(PR_SET_PDEATHSIG, SIGTERM) == 0, 2);    /* which fork clears */
    CHECK(pipe(fds) == 0, 3);
    pid = fork();
    if (pid == 0) {
        leave_waiting_child(fds[1]);
        read(fds[0], &c, 1);
        _exit(c == 'r' ? 0 : 21);
    }
    close(fds[1]);
    CHECK(waitpid(pid, NULL, 0) == pid, 4);
    CHECK(read(fds[0], &c, 1) == 1 && c == 's', 5);
}

static int test_parent_death_signal(void)
{
    TEST_ASSERT_EQ(run_child(parent_death_signal), 0, "the child is told");
    return TEST_PASS;
}

static volatile sig_atomic_t child_signals;

static void count_child(int sig)
{
    (void)sig;
    child_signals++;
}

/* A grandchild that outlives its parent, and one that has ended before it. */
static void subreaper(void)
{
    int on = 0, status;
    pid_t late, early = 0;
    int fds[2];

    CHECK(prctl(PR_GET_CHILD_SUBREAPER, &on) == 0 && on == 0, 1);
    CHECK(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0, 2);
    CHECK(prctl(PR_GET_CHILD_SUBREAPER, &on) == 0 && on == 1, 3);
    CHECK(pipe(fds) == 0, 4);

    pid_t me = getpid();
    pid_t middle = fork();
    if (middle == 0) {
        prctl(PR_GET_CHILD_SUBREAPER, &on);
        CHECK(on == 0, 30);                     /* not inherited */
        late = fork();
        if (late == 0) {
            wait_ms(100);
            _exit(getppid() == me ? 7 : 8);
        }
        early = fork();
        if (early == 0)
            _exit(9);
        wait_ms(50);
        write(fds[1], &late, sizeof(late));
        write(fds[1], &early, sizeof(early));
        _exit(0);
    }
    CHECK(read(fds[0], &late, sizeof(late)) == sizeof(late), 5);
    CHECK(read(fds[0], &early, sizeof(early)) == sizeof(early), 6);
    signal(SIGCHLD, count_child);
    while (waitpid(middle, &status, 0) < 0)
        CHECK(errno == EINTR, 7);
    CHECK(status == 0, 8);
    while (waitpid(early, &status, 0) < 0)
        CHECK(errno == EINTR, 9);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 9, 10);
    while (waitpid(late, &status, 0) < 0)
        CHECK(errno == EINTR, 11);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7, 12);
    CHECK(child_signals >= 1, 13);
    CHECK(waitpid(-1, &status, 0) == -1 && errno == ECHILD, 14);
}

static int test_subreaper(void)
{
    TEST_ASSERT_EQ(run_child(subreaper), 0, "a subreaper gets the orphans");
    return TEST_PASS;
}

static int thread_parent;

static void *record_parent(void *arg)
{
    wait_ms(50);
    thread_parent = getppid();
    return arg;
}

static void *create_and_leave(void *arg)
{
    return pthread_create(arg, NULL, record_parent, NULL) == 0 ? arg : NULL;
}

/* The parent of a thread is that of the process, also when its creator is gone. */
static void parent_of_thread(void)
{
    pthread_t creator, thread;
    void *ok;

    CHECK(pthread_create(&creator, NULL, create_and_leave, &thread) == 0, 1);
    CHECK(pthread_join(creator, &ok) == 0 && ok, 2);
    CHECK(pthread_join(thread, NULL) == 0, 3);
    CHECK(thread_parent == getppid(), 4);
}

static int test_parent_of_thread(void)
{
    TEST_ASSERT_EQ(run_child(parent_of_thread), 0, "getppid in every thread");
    return TEST_PASS;
}

/* --------------------------------------------------------------- others ------ */

static void no_new_privs(void)
{
    CHECK(prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) == 0, 1);
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) == -1 && errno == EINVAL, 2);
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 1L, 1L, 0L, 0L) == -1 && errno == EINVAL, 3);
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) == 0, 4);
    if (fork() == 0)
        _exit(prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L));

    int status;
    CHECK(wait(&status) > 0 && WEXITSTATUS(status) == 1, 5);
}

static int test_no_new_privs(void)
{
    TEST_ASSERT_EQ(run_child(no_new_privs), 0, "set once, for good");
    TEST_ASSERT_EQ(prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L), 0, "the parent is free");
    errno = 0;
    TEST_ASSERT(prctl(9999, 0L) == -1 && errno == EINVAL, "an unknown option");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "prctl_names", test_names, false },
    { "prctl_parent_death_signal", test_parent_death_signal, false },
    { "prctl_subreaper", test_subreaper, false },
    { "prctl_no_new_privs", test_no_new_privs, false },
    { "process_parent_of_thread", test_parent_of_thread, false },
};

struct test_suite test_prctl = {
    .name = "Process Settings",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
