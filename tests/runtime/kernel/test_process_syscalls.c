/*
 * test_process_syscalls.c - Process management syscall tests
 *
 * Tests for syscalls 0-17: fork, execve, exit, exit_group, wait4,
 * getpid, getppid, gettid, clone, kill, getpgid, setpgid, setsid,
 * nanosleep, clock_gettime, getuid, getgid, arch_prctl
 */

#include "test_framework.h"
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <pthread.h>

/* include libc headers that come with the kernel's uapi headers */
#include <uapi/sysinfo.h>
#include <uapi/signal.h>
#include <signal.h>
#include <stdint.h>
#include "time.h"  /* defines CLOCK_REALTIME, CLOCK_MONOTONIC from <uapi/syscall.h> */

/* Do NOT redefine SYS_* macros - they come from the kernel ABI header already via <unistd.h> */

/* signal.h macros - we can't include <signal.h> because it conflicts with kernel headers */
#define SIGCHLD    17
#define SIGUSR1    10
#define SIGTERM    15
#define SIGKILL    9
#define ECHILD     10
#define EINVAL     22
#define ENOENT     2
#define EACCES     13
#define ENOEXEC    8
#define ESRCH      3
#define EPERM      1
#define ENOMEM     12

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
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall5(long n, long a1, long a2, long a3, long a4, long a5) {
    long ret;
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return ret;
}

/* ===== fork / exit / wait4 ===== */

static int test_fork_basic(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");

    if (pid == 0) {
        /* Child */
        syscall1(SYS_exit, 42);
    } else {
        /* Parent */
        int wstatus = 0;
        pid_t waited = (pid_t)syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0);
        TEST_ASSERT_EQ(waited, pid, "wait4 should return child pid");
        TEST_ASSERT(WIFEXITED(wstatus), "child should have exited normally");
        TEST_ASSERT_EQ(WEXITSTATUS(wstatus), 42, "child exit status should be 42");
    }
    return TEST_PASS;
}

static int test_fork_pid_values(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");

    if (pid == 0) {
        /* Child: getpid should return its own PID */
        pid_t my_pid = (pid_t)syscall1(SYS_getpid, 0);
        TEST_ASSERT(my_pid > 0, "child getpid should return positive PID");

        /* getppid should return parent's PID */
        pid_t parent_pid = (pid_t)syscall1(SYS_getppid, 0);
        TEST_ASSERT(parent_pid > 0, "child getppid should return positive PID");

        syscall1(SYS_exit, 0);
    } else {
        /* Parent: getpid should return its own positive PID */
        pid_t my_pid = (pid_t)syscall1(SYS_getpid, 0);
        TEST_ASSERT(my_pid > 0, "parent getpid should return positive PID");

        int wstatus = 0;
        syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0);
    }
    return TEST_PASS;
}

static int test_wait4_no_children(void) {
    int wstatus = 0;
    pid_t ret = (pid_t)syscall4(SYS_wait4, -1, (long)&wstatus, 0, 0);
    TEST_ASSERT_EQ(ret, -ECHILD,
                   "raw wait4 should return -ECHILD when there are no children");
    return TEST_PASS;
}

static int test_wait4_bad_status_preserves_child(void)
{
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    int status = 0;

    TEST_ASSERT(pid >= 0, "fork should succeed");
    if (pid == 0) {
        syscall1(SYS_exit, 37);
        for (;;)
            ;
    }

    long bad = syscall4(SYS_wait4, pid, 1, 0, 0);
    TEST_ASSERT_EQ(bad, -EFAULT,
                   "wait4 with an invalid status pointer should return EFAULT");

    long reaped = syscall4(SYS_wait4, pid, (long)&status, 0, 0);
    TEST_ASSERT_EQ(reaped, pid,
                   "a failed status copy must leave the child waitable");
    TEST_ASSERT(WIFEXITED(status), "child should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 37,
                   "wait status should retain the child's exit code");
    return TEST_PASS;
}

static int test_wait4_wrong_pid(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");

    if (pid == 0) {
        syscall1(SYS_exit, 0);
    } else {
        int wstatus = 0;
        pid_t ret = (pid_t)syscall4(SYS_wait4, pid + 100, (long)&wstatus, 0, 0);
        TEST_ASSERT_EQ(ret, -ECHILD,
                       "raw wait4 should return -ECHILD for a non-child pid");

        /* Now wait correctly */
        syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0);
    }
    return TEST_PASS;
}

/* ===== execve ===== */

static int test_execve_nonexistent(void) {
    char *argv[] = { "/nonexistent", NULL };
    char *envp[] = { NULL };
    long ret = syscall3(SYS_execve, (long)"/nonexistent", (long)argv, (long)envp);
    TEST_ASSERT_EQ(ret, -ENOENT, "execve nonexistent should return -ENOENT");
    return TEST_PASS;
}

static int test_execve_empty_env(void) {
    /* The child replaces itself, so the test runner has to be the parent.
     * An empty environment exercises the envp[] = { NULL } path. */
    char *argv[] = { "hello", NULL };
    char *envp[] = { NULL };
    int wstatus = 0;
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        syscall3(SYS_execve, (long)"hello", (long)argv, (long)envp);
        syscall1(SYS_exit, 127);
    }
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFEXITED(wstatus), "hello should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(wstatus), 0, "hello should exit 0 with an empty environment");
    return TEST_PASS;
}

/* Run hello with these, and return what execve says or 0 if the program did well. */
static long exec_hello(char *const argv[], char *const envp[]) {
    int wstatus = 0;
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);

    if (pid == 0) {
        long rc = syscall3(SYS_execve, (long)"hello", (long)argv, (long)envp);

        syscall1(SYS_exit, rc < 0 ? -rc : 255);
    }
    if (pid < 0 || syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0) != pid || !WIFEXITED(wstatus))
        return -EIO;
    return -WEXITSTATUS(wstatus);
}

/* Run a script with the arguments "a" and "b c". The exit status, or what execve says. */
static int run_script(const char *text) {
    static const char path[] = "/tmp/script";
    char *argv[] = { "other name", "a", "b c", NULL };
    char *envp[] = { NULL };
    int wstatus = 0, fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    pid_t pid;

    if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text))
        return -EIO;
    close(fd);
    pid = fork();
    if (pid == 0) {
        execve(path, argv, envp);
        _exit(100 + errno);
    }
    waitpid(pid, &wstatus, 0);
    unlink(path);
    if (!WIFEXITED(wstatus))
        return -EIO;
    return WEXITSTATUS(wstatus) > 100 ? 100 - WEXITSTATUS(wstatus) : WEXITSTATUS(wstatus);
}

static int test_execve_script(void) {
    static const char check[] =
        "[ \"$0,$#,$1,$2,$-\" = \"/tmp/script,2,a,b c,e\" ] && exit 42\n";
    char text[400] = "#! /bin/sh  -e \n";

    strcat(text, check);
    TEST_ASSERT_EQ(run_script(text), 42, "the script gets its path and its arguments");
    TEST_ASSERT_EQ(run_script("#!/bin/sh\nexit $#"), 2, "without an argument");
    TEST_ASSERT_EQ(run_script("#!/nonexistent\n"), -ENOENT, "without the program");
    TEST_ASSERT_EQ(run_script("#!  \n"), -ENOEXEC, "without a name");
    TEST_ASSERT_EQ(run_script("#!/tmp/script\n"), -ELOOP, "a script that runs itself");
    memset(text, 'x', sizeof(text) - 1);
    memcpy(text, "#!", 2);
    TEST_ASSERT_EQ(run_script(text), -ENOEXEC, "a line that is too long");
    return TEST_PASS;
}

static int test_execve_many_arguments(void) {
    enum { COUNT = 2000, LONG = 300000 };
    char **argv = calloc(COUNT + 1, sizeof(*argv));
    char *text = malloc(LONG);
    char *envp[] = { text, NULL };
    volatile uintptr_t bad = 8;

    TEST_ASSERT(argv && text, "no memory");
    memset(text, 'x', LONG - 1);
    text[LONG - 1] = '\0';
    for (int i = 0; i < COUNT; i++)
        argv[i] = "argument";
    argv[COUNT / 2] = text;
    TEST_ASSERT_EQ(exec_hello(argv, envp), 0, "many and long arguments should work");
    for (int i = 0; i < 8; i++)
        argv[i] = text;
    TEST_ASSERT_EQ(exec_hello(argv, envp), -E2BIG, "more than 2 MiB should be too much");
    TEST_ASSERT_EQ(exec_hello((char *const *)bad, envp), -EFAULT, "argv is no address");
    argv[0] = (char *)bad;
    TEST_ASSERT_EQ(exec_hello(argv, envp), -EFAULT, "an argument is no address");
    TEST_ASSERT_EQ(exec_hello(NULL, NULL), 0, "no arguments should work");
    free(text);
    free(argv);
    return TEST_PASS;
}

static int test_execve_not_executable(void) {
    char *argv[] = { "/etc/passwd", NULL };
    char *envp[] = { NULL };
    long ret = syscall3(SYS_execve, (long)"/etc/passwd", (long)argv, (long)envp);
    TEST_ASSERT(ret < 0, "execve non-existent should fail");
    return TEST_PASS;
}

/* ===== getpid / getppid / gettid ===== */

static int test_getpid_positive(void) {
    pid_t pid = (pid_t)syscall1(SYS_getpid, 0);
    TEST_ASSERT(pid > 0, "getpid should return positive PID");
    return TEST_PASS;
}

static int test_getppid_positive(void) {
    pid_t ppid = (pid_t)syscall1(SYS_getppid, 0);
    TEST_ASSERT(ppid > 0, "getppid should return positive PID");
    return TEST_PASS;
}

static int test_gettid_positive(void) {
    pid_t tid = (pid_t)syscall1(SYS_gettid, 0);
    TEST_ASSERT(tid > 0, "gettid should return positive TID");
    return TEST_PASS;
}

/* ===== clone ===== */

static int test_clone_basic(void) {
    /* Simple clone without CLONE_VM - creates a new process. The child
     * stack is a static array rather than a malloc'd block: this is a
     * kernel test and the kernel does not own the userspace allocator, so
     * a malloc failure here would be a false positive about the clone. */
    unsigned char stack[65536];
    int child_tid = 0;
    int flags = SIGCHLD; /* No CLONE_VM = new process */
    long ret = syscall5(SYS_clone, flags,
                (long)(stack + sizeof(stack)), 0,
                (long)&child_tid, 0);

    TEST_ASSERT(ret >= 0, "clone should not fail");

    if (ret == 0) {
        /* Child */
        syscall1(SYS_exit, 0);
    } else {
        /* Parent */
        int wstatus = 0;
        syscall4(SYS_wait4, ret, (long)&wstatus, 0, 0);
        TEST_ASSERT(WIFEXITED(wstatus), "cloned child should exit normally");
    }
    return TEST_PASS;
}

static __thread int thread_tls_probe;
static pthread_mutex_t thread_probe_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t thread_probe_cond = PTHREAD_COND_INITIALIZER;
static int thread_probe_ready;
static pid_t thread_probe_pid;
static pid_t thread_probe_tid;

static void *thread_probe_entry(void *arg)
{
    (void)arg;
    thread_tls_probe = 99;
    thread_probe_pid = getpid();
    thread_probe_tid = gettid();
    pthread_mutex_lock(&thread_probe_mutex);
    thread_probe_ready = 1;
    pthread_cond_signal(&thread_probe_cond);
    pthread_mutex_unlock(&thread_probe_mutex);
    return (void *)(uintptr_t)thread_tls_probe;
}

static int group_pipe[2];

static void *group_blocked_thread(void *arg)
{
    char c;

    (void)arg;
    read(group_pipe[0], &c, 1);
    return NULL;
}

static void *group_sleeping_thread(void *arg)
{
    struct timespec nap = { 0, 300000000 };

    (void)arg;
    nanosleep(&nap, NULL);
    return NULL;
}

static void *group_typing_thread(void *arg)
{
    char c;

    (void)arg;
    read(0, &c, 1);
    return NULL;
}

/* arg is the signal to die from, or 0 for exit_group(6). */
static void *group_ending_thread(void *arg)
{
    struct timespec nap = { 0, 50000000 };

    nanosleep(&nap, NULL);
    if (arg)
        kill(gettid(), (int)(uintptr_t)arg);
    syscall1(SYS_exit_group, 6);
    return NULL;
}

/* One thread ends the process: the others go with it, whatever they wait for,
 * and the parent learns why. */
static int test_thread_ends_process(void)
{
    static const int signals[] = { 0, SIGTERM, SIGKILL };

    for (size_t i = 0; i < sizeof(signals) / sizeof(*signals); i++) {
        int sig = signals[i];
        int status = -1;
        int pid;
        char c;

        TEST_ASSERT_EQ(pipe(group_pipe), 0, "pipe should succeed");
        pid = fork();
        if (pid == 0) {
            pthread_t t[4];

            pthread_create(&t[0], NULL, group_blocked_thread, NULL);
            pthread_create(&t[1], NULL, group_sleeping_thread, NULL);
            pthread_create(&t[2], NULL, group_typing_thread, NULL);
            pthread_create(&t[3], NULL, group_ending_thread,
                           (void *)(uintptr_t)sig);
            group_blocked_thread(NULL);
            _exit(1);
        }
        close(group_pipe[1]);
        TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "the parent is woken");
        if (sig)
            TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == sig,
                        "the status names the signal");
        else
            TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 6,
                        "the status is the exit code");
        /* End of file: no thread is left that holds the write end. */
        TEST_ASSERT_EQ(read(group_pipe[0], &c, 1), 0, "every thread is gone");
        close(group_pipe[0]);
    }
    /* Outlive the sleeping threads' timers, which must have been removed. */
    nanosleep(&(struct timespec){ 0, 350000000 }, NULL);
    return TEST_PASS;
}

static int test_pthread_create_join(void)
{
    pthread_t thread;
    void *result = NULL;
    pid_t parent_pid = getpid();

    thread_tls_probe = 7;
    thread_probe_ready = 0;
    TEST_ASSERT_EQ(pthread_create(&thread, NULL, thread_probe_entry, NULL), 0,
                   "pthread_create should start a shared-VM thread");
    TEST_ASSERT_EQ(pthread_mutex_lock(&thread_probe_mutex), 0,
                   "mutex lock should succeed");
    while (!thread_probe_ready)
        TEST_ASSERT_EQ(pthread_cond_wait(&thread_probe_cond,
                                         &thread_probe_mutex), 0,
                       "condition wait should wake after signal");
    TEST_ASSERT_EQ(pthread_mutex_unlock(&thread_probe_mutex), 0,
                   "mutex unlock should succeed");

    TEST_ASSERT_EQ(pthread_join(thread, &result), 0,
                   "join should wait for clear-TID and reap the thread");
    TEST_ASSERT_EQ((uintptr_t)result, 99,
                   "thread return value should survive join");
    TEST_ASSERT_EQ(thread_tls_probe, 7,
                   "thread-local storage should remain private");
    TEST_ASSERT_EQ(thread_probe_pid, parent_pid,
                   "threads in one group should share getpid");
    TEST_ASSERT_NE(thread_probe_tid, parent_pid,
                   "new thread should have a distinct gettid");
    return TEST_PASS;
}

/* ===== kill ===== */

static int test_kill_self(void) {
    struct sigaction ign;
    struct sigaction dfl;

    memset(&ign, 0, sizeof(ign));
    memset(&dfl, 0, sizeof(dfl));
    ign.sa_handler = SIG_IGN;
    dfl.sa_handler = SIG_DFL;
    TEST_ASSERT_EQ(sigaction(SIGUSR1, &ign, 0), 0, "ignoring SIGUSR1 should succeed");
    TEST_ASSERT_EQ(kill(getpid(), SIGUSR1), 0, "kill self with an ignored signal should succeed");
    TEST_ASSERT_EQ(sigaction(SIGUSR1, &dfl, 0), 0, "restoring SIGUSR1 should succeed");
    return TEST_PASS;
}

static int test_kill_invalid_pid(void) {
    long ret = syscall2(SYS_kill, 999999, SIGTERM);
    TEST_ASSERT_EQ(ret, -ESRCH, "kill invalid PID should return -ESRCH");
    return TEST_PASS;
}

static int test_kill_invalid_signal(void) {
    pid_t pid = (pid_t)syscall1(SYS_getpid, 0);
    long ret = syscall2(SYS_kill, pid, 999);
    TEST_ASSERT_EQ(ret, -EINVAL, "kill invalid signal should return -EINVAL");
    return TEST_PASS;
}

static volatile int sig_hits;

static void sig_count_handler(int sig) {
    (void)sig;
    sig_hits++;
}

static int install_count_handler(int sig) {
    struct sigaction act;

    memset(&act, 0, sizeof(act));
    act.sa_handler = sig_count_handler;
    sigemptyset(&act.sa_mask);
    sig_hits = 0;
    return sigaction(sig, &act, 0);
}

static void restore_default(int sig) {
    struct sigaction dfl;

    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigaction(sig, &dfl, 0);
}

static int test_tkill_self_and_errors(void) {
    long tid = syscall1(SYS_gettid, 0);

    TEST_ASSERT(tid > 0, "gettid should return a live thread id");
    TEST_ASSERT_EQ(install_count_handler(SIGUSR1), 0, "installing a handler should succeed");
    TEST_ASSERT_EQ(tkill((pid_t)tid, SIGUSR1), 0, "tkill should signal the named thread");
    TEST_ASSERT_EQ(sig_hits, 1, "the self-directed signal should run its handler");
    TEST_ASSERT_EQ(syscall2(SYS_tkill, 0x7fffffff, 0), -ESRCH, "tkill of a missing tid should return ESRCH");
    TEST_ASSERT_EQ(syscall2(SYS_tkill, tid, 65), -EINVAL, "tkill should reject an out-of-range signal");
    restore_default(SIGUSR1);
    return TEST_PASS;
}

static int test_nanosleep_interrupted_by_signal(void) {
    pid_t pid;
    int status = 0;

    TEST_ASSERT_EQ(install_count_handler(SIGUSR1), 0,
                   "installing a handler should succeed");
    pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        struct timespec req = { 10, 0 };
        struct timespec rem = { 0, 0 };
        int rc = nanosleep(&req, &rem);
        int why = 0;

        if (rc != -1)
            why |= 1;
        if (errno != EINTR)
            why |= 2;
        if (sig_hits != 1)
            why |= 4;
        if (rem.tv_sec <= 0 && rem.tv_nsec <= 0)
            why |= 8;

        syscall1(SYS_exit, why);
    }

    {
        struct timespec delay = { 0, 100000000 };
        nanosleep(&delay, NULL);
    }
    TEST_ASSERT_EQ(kill(pid, SIGUSR1), 0, "sending SIGUSR1 to the sleeper should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&status, 0, 0), pid,
                   "wait4 should collect the interrupted sleeper");
    restore_default(SIGUSR1);
    TEST_ASSERT(WIFEXITED(status), "the interrupted sleeper should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 0,
                   "nanosleep should return EINTR, run the handler, and report remaining time");
    return TEST_PASS;
}

static int test_wait4_interrupted_by_signal(void) {
    pid_t sender;
    pid_t victim;
    int status = 0;
    long ret;

    /* The waiter (this process) must be interrupted by SIGUSR1 while blocked
     * in wait4. A sender child signals us, and a victim child stays alive so
     * the wait has something real to block on. */
    TEST_ASSERT_EQ(install_count_handler(SIGUSR1), 0,
                   "installing a handler should succeed");

    victim = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(victim >= 0, "fork should not fail");
    if (victim == 0) {
        struct timespec req = { 0, 300000000 };

        nanosleep(&req, NULL);
        syscall1(SYS_exit, 42);
    }

    sender = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(sender >= 0, "fork should not fail");
    if (sender == 0) {
        struct timespec delay = { 0, 50000000 };

        nanosleep(&delay, NULL);
        kill(getppid(), SIGUSR1);
        syscall1(SYS_exit, 0);
    }

    /* Not for any child: the sender may have exited too by the time we run. */
    ret = syscall4(SYS_wait4, victim, (long)&status, 0, 0);
    TEST_ASSERT_EQ(ret, -EINTR,
                   "wait4 should return EINTR when woken by a signal");
    TEST_ASSERT_EQ(sig_hits, 1, "the handler should have run once");

    /* Reap both children. The sender is already a zombie; the victim exits
     * after its sleep. */
    TEST_ASSERT_EQ(syscall4(SYS_wait4, -1, (long)&status, 0, 0), sender,
                   "wait4 should reap the sender next");
    TEST_ASSERT_EQ(syscall4(SYS_wait4, victim, (long)&status, 0, 0), victim,
                   "wait4 should reap the victim");
    TEST_ASSERT(WIFEXITED(status), "the victim should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 42, "the victim should exit 42");

    restore_default(SIGUSR1);
    return TEST_PASS;
}

static int test_blocking_read_interrupted_by_signal(void) {
    pid_t pid;
    int status = 0;
    long wr = 0;

    /* A forked child blocks in read(0). A SIGUSR1 from us must make the
     * blocking read return -1/errno=EINTR and run the handler. No console
     * input is injected, so the read has nothing to return data and stays
     * blocking until the signal. */
    pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        char c;
        ssize_t rc;

        TEST_ASSERT_EQ(install_count_handler(SIGUSR1), 0,
                       "installing a handler should succeed");
        errno = 0;
        rc = read(0, &c, 1);
        syscall1(SYS_exit, (rc == -1 && errno == EINTR && sig_hits == 1) ? 0 : 1);
    }

    {
        struct timespec d = { 0, 100000000 };

        nanosleep(&d, NULL);
    }
    TEST_ASSERT_EQ(kill(pid, SIGUSR1), 0, "sending SIGUSR1 to the reader should succeed");

    /* Reap with WNOHANG so a regression cannot hang the whole suite; the
     * reader should have exited as soon as the signal arrived. */
    for (int tries = 0; tries < 40; tries++) {
        wr = syscall4(SYS_wait4, pid, (long)&status, WNOHANG, 0);
        if (wr == pid)
            break;
        {
            struct timespec d = { 0, 50000000 };

            nanosleep(&d, NULL);
        }
    }
    if (wr != pid) {
        kill(pid, SIGKILL);
        syscall4(SYS_wait4, pid, (long)&status, 0, 0);
    }
    TEST_ASSERT_EQ(wr, pid, "wait4 should collect the interrupted reader");
    TEST_ASSERT(WIFEXITED(status), "the reader should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 0,
                    "blocking read should return EINTR when interrupted by a signal");
    restore_default(SIGUSR1);
    return TEST_PASS;
}

static volatile int alt_hits;
static volatile uintptr_t alt_handler_sp;

static void alt_stack_handler(int sig)
{
    (void)sig;
    volatile uintptr_t probe = (uintptr_t)&probe;

    alt_handler_sp = probe;
    alt_hits++;
}

static int test_sigaltstack_runs_on_alt(void)
{
    static unsigned char alt_storage[SIGSTKSZ] __attribute__((aligned(16)));
    struct sigaction act;
    stack_t ss, oss;

    memset(&act, 0, sizeof(act));
    act.sa_handler = alt_stack_handler;
    act.sa_flags = SA_ONSTACK;
    sigemptyset(&act.sa_mask);
    TEST_ASSERT_EQ(sigaction(SIGUSR2, &act, 0), 0,
                   "installing an SA_ONSTACK handler should succeed");

    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = alt_storage;
    ss.ss_size = sizeof(alt_storage);
    ss.ss_flags = 0;
    TEST_ASSERT_EQ(sigaltstack(&ss, NULL), 0,
                   "sigaltstack should accept the alternate stack");

    memset(&oss, 0, sizeof(oss));
    TEST_ASSERT_EQ(sigaltstack(NULL, &oss), 0, "sigaltstack query should succeed");
    TEST_ASSERT_EQ((uintptr_t)oss.ss_sp, (uintptr_t)alt_storage,
                   "query should return the configured stack");
    TEST_ASSERT_EQ(oss.ss_size, sizeof(alt_storage),
                   "query should return the configured size");
    TEST_ASSERT_EQ(oss.ss_flags, 0,
                   "the task is not on the alternate stack yet");

    alt_hits = 0;
    alt_handler_sp = 0;
    TEST_ASSERT_EQ(raise(SIGUSR2), 0, "raise should deliver the signal");
    TEST_ASSERT_EQ(alt_hits, 1, "the SA_ONSTACK handler should run once");
    TEST_ASSERT(alt_handler_sp >= (uintptr_t)alt_storage &&
                alt_handler_sp < (uintptr_t)alt_storage + sizeof(alt_storage),
                "the SA_ONSTACK handler should have run on the alternate stack");

    memset(&oss, 0, sizeof(oss));
    TEST_ASSERT_EQ(sigaltstack(NULL, &oss), 0, "second query should succeed");
    TEST_ASSERT_EQ(oss.ss_flags, 0,
                   "SS_ONSTACK should clear once the handler returns");

    /* A handler without SA_ONSTACK must keep running on the main stack. */
    memset(&act, 0, sizeof(act));
    act.sa_handler = alt_stack_handler;
    act.sa_flags = 0;
    sigemptyset(&act.sa_mask);
    TEST_ASSERT_EQ(sigaction(SIGUSR2, &act, 0), 0,
                   "installing a plain handler should succeed");
    alt_handler_sp = 0;
    TEST_ASSERT_EQ(raise(SIGUSR2), 0, "raise should deliver the signal");
    TEST_ASSERT(alt_handler_sp != 0 &&
                (alt_handler_sp < (uintptr_t)alt_storage ||
                 alt_handler_sp >= (uintptr_t)alt_storage + sizeof(alt_storage)),
                "a plain handler should run on the main stack, not the alternate");

    /* Restore the default and disable the alternate stack. */
    memset(&act, 0, sizeof(act));
    act.sa_handler = SIG_DFL;
    TEST_ASSERT_EQ(sigaction(SIGUSR2, &act, 0), 0, "restoring SIGUSR2 should succeed");
    memset(&ss, 0, sizeof(ss));
    ss.ss_flags = SS_DISABLE;
    TEST_ASSERT_EQ(sigaltstack(&ss, NULL), 0, "disabling the alt stack should succeed");
    memset(&oss, 0, sizeof(oss));
    TEST_ASSERT_EQ(sigaltstack(NULL, &oss), 0, "query after disable should succeed");
    TEST_ASSERT_EQ(oss.ss_flags & SS_DISABLE, SS_DISABLE,
                   "a disabled alternate stack should report SS_DISABLE");

    return TEST_PASS;
}

static volatile int info_hits;
static volatile int info_signo;
static volatile int info_code;
static volatile int info_pid;

static void siginfo_handler(int sig, struct siginfo_t *info, void *uctx)
{
    (void)sig;
    (void)uctx;
    info_signo = info->si_signo;
    info_code = info->si_code;
    info_pid = info->si_pid;
    info_hits++;
}

static int test_siginfo_handlers(void) {
    struct sigaction act;

    memset(&act, 0, sizeof(act));
    act.sa_handler = (sighandler_t)(uintptr_t)(void *)siginfo_handler;
    act.sa_flags = SA_SIGINFO;
    sigemptyset(&act.sa_mask);
    TEST_ASSERT_EQ(sigaction(SIGUSR2, &act, 0), 0,
                   "installing an SA_SIGINFO handler should succeed");

    info_hits = 0;
    info_signo = 0;
    info_code = 0;
    info_pid = 0;
    TEST_ASSERT_EQ(raise(SIGUSR2), 0, "raise should deliver the signal");
    TEST_ASSERT_EQ(info_hits, 1, "the SA_SIGINFO handler should run once");
    TEST_ASSERT_EQ(info_signo, SIGUSR2,
                   "siginfo.si_signo should be the delivered signal");
    TEST_ASSERT_EQ(info_code, SI_TKILL,
                   "siginfo.si_code should report a signal to this thread");
    TEST_ASSERT_EQ(info_pid, getpid(),
                   "a raise from ourselves should name our own pid as sender");

    memset(&act, 0, sizeof(act));
    act.sa_handler = SIG_DFL;
    TEST_ASSERT_EQ(sigaction(SIGUSR2, &act, 0), 0, "restoring SIGUSR2 should succeed");
    return TEST_PASS;
}

static int test_wait4_stop_continue(void) {
    pid_t pid;
    int wstatus = 0;
    long r;

    pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        /* Stop ourselves; after SIGCONT, stay alive briefly so the parent can
         * observe the continuation, then exit 9. */
        raise(SIGSTOP);
        nanosleep(&(struct timespec){ 0, 300000000 }, NULL);
        syscall1(SYS_exit, 9);
    }

    /* Without WUNTRACED a stopped child is not a reportable event, even with
     * WNOHANG. (Whatever the child's state, this must not fail or hang.) */
    r = syscall4(SYS_wait4, pid, (long)&wstatus, WNOHANG, 0);
    TEST_ASSERT(r == 0 || r == pid,
                "WNOHANG wait4 must report nothing or an exit, never an error");

    /* WUNTRACED blocks until the child stops and then reports the stop once. */
    memset(&wstatus, 0, sizeof(wstatus));
    r = syscall4(SYS_wait4, pid, (long)&wstatus, WUNTRACED, 0);
    TEST_ASSERT_EQ(r, pid, "wait4(WUNTRACED) should report the stopped child");
    TEST_ASSERT_EQ(wstatus & 0xFF, 0x7F,
                "the status should say the child stopped");
    TEST_ASSERT_EQ(WSTOPSIG(wstatus), SIGSTOP,
                   "the stopping signal should be SIGSTOP");

    /* A second WUNTRACED wait must not repeat the same stop. */
    memset(&wstatus, 0, sizeof(wstatus));
    wstatus = 0x01010101;   /* poison: it must be left untouched */
    r = syscall4(SYS_wait4, pid, (long)&wstatus, WUNTRACED | WNOHANG, 0);
    TEST_ASSERT_EQ(r, 0, "the stop should not be reported twice");
    TEST_ASSERT_EQ(wstatus, 0x01010101, "no report means no status write");

    /* Continue the child; WCONTINUED reports the resume. */
    TEST_ASSERT_EQ(kill(pid, SIGCONT), 0, "SIGCONT should succeed");
    memset(&wstatus, 0, sizeof(wstatus));
    r = syscall4(SYS_wait4, pid, (long)&wstatus, WCONTINUED, 0);
    TEST_ASSERT_EQ(r, pid, "wait4(WCONTINUED) should report the continued child");
    TEST_ASSERT(WIFCONTINUED(wstatus), "the status should say the child continued");

    /* The child runs to its exit; reap it. */
    memset(&wstatus, 0, sizeof(wstatus));
    r = syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0);
    TEST_ASSERT_EQ(r, pid, "wait4 should reap the child");
    TEST_ASSERT(WIFEXITED(wstatus), "the child should have exited normally");
    TEST_ASSERT_EQ(WEXITSTATUS(wstatus), 9, "the child should exit 9");

    return TEST_PASS;
}

static int test_waitid_exit(void) {
    struct siginfo_t info;
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0)
        syscall1(SYS_exit, 42);

    /* WNOWAIT reports the exit and leaves it for the next call. */
    memset(&info, 0xff, sizeof(info));
    TEST_ASSERT_EQ(waitid(P_PID, pid, &info, WEXITED | WNOWAIT), 0,
                   "waitid returns 0, not the pid");
    TEST_ASSERT_EQ(info.si_signo, SIGCHLD, "si_signo");
    TEST_ASSERT_EQ(info.si_code, CLD_EXITED, "si_code");
    TEST_ASSERT_EQ(info.si_pid, pid, "si_pid");
    TEST_ASSERT_EQ(info.si_status, 42, "si_status is the exit code");

    /* An exited child can never stop, so this must not block. */
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_PID, pid, (long)&info, WSTOPPED),
                   -ECHILD, "only exits are left to report");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_PID, pid, 1, WEXITED), -EFAULT,
                   "a bad pointer is EFAULT");

    memset(&info, 0, sizeof(info));
    TEST_ASSERT_EQ(waitid(P_ALL, 0, &info, WEXITED), 0,
                   "neither of those consumed the child");
    TEST_ASSERT_EQ(info.si_pid, pid, "it is still the same child");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_PID, pid, (long)&info, WEXITED),
                   -ECHILD, "now it is reaped");
    return TEST_PASS;
}

static int test_waitid_signals(void) {
    struct siginfo_t info;
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        raise(SIGSTOP);
        for (;;)
            syscall1(SYS_sched_yield, 0);
    }

    TEST_ASSERT_EQ(waitid(P_PGID, 0, &info, WSTOPPED), 0,
                   "group 0 is the caller's, which the child is in");
    TEST_ASSERT_EQ(info.si_code, CLD_STOPPED, "the child stopped");
    TEST_ASSERT_EQ(info.si_status, SIGSTOP, "by SIGSTOP");

    memset(&info, 0xff, sizeof(info));
    TEST_ASSERT_EQ(waitid(P_PID, pid, &info, WSTOPPED | WEXITED | WNOHANG), 0,
                   "nothing more to report is success");
    TEST_ASSERT_EQ(info.si_pid, 0, "with si_pid 0");

    TEST_ASSERT_EQ(kill(pid, SIGCONT), 0, "SIGCONT should succeed");
    TEST_ASSERT_EQ(waitid(P_PID, pid, &info, WCONTINUED), 0, "wait for it");
    TEST_ASSERT_EQ(info.si_code, CLD_CONTINUED, "the child continued");
    TEST_ASSERT_EQ(info.si_status, SIGCONT, "by SIGCONT");

    TEST_ASSERT_EQ(kill(pid, SIGKILL), 0, "SIGKILL should succeed");
    TEST_ASSERT_EQ(waitid(P_PID, pid, &info, WEXITED), 0, "wait for the end");
    TEST_ASSERT_EQ(info.si_code, CLD_KILLED, "the child was killed");
    TEST_ASSERT_EQ(info.si_status, SIGKILL, "by SIGKILL");
    return TEST_PASS;
}

static int test_waitid_errors(void) {
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_ALL, 0, 0, WEXITED), -ECHILD,
                   "no children");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_ALL, 0, 0, WNOHANG), -EINVAL,
                   "no event requested");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_ALL, 0, 0, WEXITED | 0x100), -EINVAL,
                   "unknown option");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, 9, 0, 0, WEXITED), -EINVAL,
                   "unknown idtype");
    TEST_ASSERT_EQ(syscall4(SYS_waitid, P_PID, 0, 0, WEXITED), -EINVAL,
                   "pid 0 names no child");
    return TEST_PASS;
}

static int test_getpgrp_libc(void) {
    TEST_ASSERT_EQ(getpgrp(), getpgid(0), "getpgrp should equal getpgid(0)");
    TEST_ASSERT_EQ(getpgid(getpid()), getpgrp(), "getpgid of self should equal getpgrp");
    return TEST_PASS;
}

static int test_setpgid_libc(void) {
    TEST_ASSERT_EQ(setpgid(0, 0), 0, "setpgid(0, 0) should succeed");
    TEST_ASSERT_EQ(getpgrp(), getpid(), "after setpgid(0, 0) the group should be the process");
    return TEST_PASS;
}

static int test_setsid_child(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    int wstatus = 0;

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        pid_t sid = setsid();
        syscall1(SYS_exit, sid == getpid() ? 0 : 1);
    }
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFEXITED(wstatus), "the child should exit normally");
    TEST_ASSERT_EQ(WEXITSTATUS(wstatus), 0, "setsid in a non-leader child should return its own pid");
    return TEST_PASS;
}

static int test_signal_handler_runs_on_return(void) {
    TEST_ASSERT_EQ(install_count_handler(SIGUSR1), 0, "installing a handler should succeed");
    TEST_ASSERT_EQ(kill(getpid(), SIGUSR1), 0, "kill self should succeed");
    TEST_ASSERT_EQ(sig_hits, 1, "the handler should have run before kill returned");
    restore_default(SIGUSR1);
    return TEST_PASS;
}

static int test_signal_blocked_until_unblocked(void) {
    sigset_t set, old, pending;

    TEST_ASSERT_EQ(install_count_handler(SIGUSR2), 0, "installing a handler should succeed");
    sigemptyset(&set);
    sigaddset(&set, SIGUSR2);
    TEST_ASSERT_EQ(sigprocmask(SIG_BLOCK, &set, &old), 0, "blocking SIGUSR2 should succeed");
    TEST_ASSERT_EQ(kill(getpid(), SIGUSR2), 0, "kill self should succeed");
    TEST_ASSERT_EQ(sig_hits, 0, "a blocked signal must not run its handler");
    TEST_ASSERT_EQ(sigpending(&pending), 0, "sigpending should succeed");
    TEST_ASSERT_EQ(sigismember(&pending, SIGUSR2), 1, "the blocked signal should be pending");
    TEST_ASSERT_EQ(sigprocmask(SIG_UNBLOCK, &set, 0), 0, "unblocking SIGUSR2 should succeed");
    TEST_ASSERT_EQ(sig_hits, 1, "the handler should run once the signal is unblocked");
    TEST_ASSERT_EQ(sigprocmask(SIG_SETMASK, &old, 0), 0, "restoring the mask should succeed");
    restore_default(SIGUSR2);
    return TEST_PASS;
}

static int test_wait4_unknown_option(void) {
    int wstatus = 0;
    TEST_ASSERT_EQ(syscall4(SYS_wait4, -1, (long)&wstatus, 0x100, 0), -EINVAL, "an unknown wait option should return EINVAL");
    return TEST_PASS;
}

static int test_wait4_stop_options_accepted(void) {
    int wstatus = 0;
    long ret = syscall4(SYS_wait4, -1, (long)&wstatus, WUNTRACED | WCONTINUED | WNOHANG, 0);
    TEST_ASSERT(ret != -EINVAL, "WUNTRACED and WCONTINUED are valid options");
    return TEST_PASS;
}

static int test_signal_default_terminates(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    int wstatus = 0;

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        kill(getpid(), SIGTERM);
        syscall1(SYS_exit, 3);
    }
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFSIGNALED(wstatus), "a child killed by SIGTERM should report a signal death");
    TEST_ASSERT_EQ(WTERMSIG(wstatus), SIGTERM, "the terminating signal should be SIGTERM");
    return TEST_PASS;
}

static int test_kill_other_process_handler(void) {
    pid_t parent = getpid();
    pid_t pid;
    int wstatus = 0;

    TEST_ASSERT_EQ(install_count_handler(SIGUSR2), 0, "installing a handler should succeed");
    pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        kill(parent, SIGUSR2);
        syscall1(SYS_exit, 0);
    }
    /* The child's SIGUSR2 interrupts the blocking wait4 with EINTR (wait4 is
     * interruptible), so retry until the child is actually reaped. */
    long wr;
    do {
        wr = syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0);
    } while (wr == -EINTR);
    TEST_ASSERT_EQ(wr, pid, "wait4 should return the child");
    TEST_ASSERT_EQ(sig_hits, 1, "a signal sent from another process should run the handler once");
    restore_default(SIGUSR2);
    return TEST_PASS;
}

static int test_signal_interrupts_busy_loop(void) {
    pid_t pid;
    int wstatus = 0;

    TEST_ASSERT_EQ(install_count_handler(SIGUSR2), 0, "installing a handler should succeed");
    pid = (pid_t)syscall1(SYS_fork, 0);
    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        while (sig_hits == 0)
            ;
        syscall1(SYS_exit, 7);
    }
    TEST_ASSERT_EQ(kill(pid, SIGUSR2), 0, "SIGUSR2 to a busy child should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFEXITED(wstatus), "a busy child should exit normally once its handler has run");
    TEST_ASSERT_EQ(WEXITSTATUS(wstatus), 7, "the child should have seen its handler run");
    restore_default(SIGUSR2);
    return TEST_PASS;
}

static int test_kill_sigkill_other(void) {
    struct timespec req = { .tv_sec = 0, .tv_nsec = 10000000 };
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    int wstatus = 0;

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        for (;;)
            syscall2(SYS_nanosleep, (long)&req, 0);
    }
    TEST_ASSERT_EQ(kill(pid, SIGKILL), 0, "SIGKILL to a child should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFSIGNALED(wstatus), "a SIGKILLed child should report a signal death");
    TEST_ASSERT_EQ(WTERMSIG(wstatus), SIGKILL, "the terminating signal should be SIGKILL");
    return TEST_PASS;
}

static int test_fault_raises_sigsegv(void) {
    pid_t pid = (pid_t)syscall1(SYS_fork, 0);
    int wstatus = 0;

    TEST_ASSERT(pid >= 0, "fork should not fail");
    if (pid == 0) {
        volatile int *wild = (volatile int *)0;
        *wild = 1;
        syscall1(SYS_exit, 3);
    }
    TEST_ASSERT_EQ(syscall4(SYS_wait4, pid, (long)&wstatus, 0, 0), pid, "wait4 should return the child");
    TEST_ASSERT(WIFSIGNALED(wstatus), "a faulting child should report a signal death");
    TEST_ASSERT_EQ(WTERMSIG(wstatus), SIGSEGV, "a null write should raise SIGSEGV");
    return TEST_PASS;
}

/* ===== getpgid / setpgid / setsid ===== */

static int test_getpgid_self(void) {
    pid_t pid = (pid_t)syscall1(SYS_getpid, 0);
    long ret = syscall2(SYS_getpgid, pid, 0);
    TEST_ASSERT(ret >= 0, "getpgid self should succeed");
    return TEST_PASS;
}

static int test_setpgid_self(void) {
    pid_t pid = (pid_t)syscall1(SYS_getpid, 0);
    long ret = syscall2(SYS_setpgid, pid, pid);
    TEST_ASSERT(ret == 0 || ret == -EPERM, "setpgid to self should work or EPERM");
    return TEST_PASS;
}

static int test_setsid(void) {
    long ret = syscall1(SYS_setsid, 0);
    /* May fail if already session leader */
    TEST_ASSERT(ret >= 0 || ret == -EPERM, "setsid should succeed or return -EPERM");
    return TEST_PASS;
}

/* ===== nanosleep ===== */

static int test_nanosleep_basic(void) {
    struct timespec req = { .tv_sec = 0, .tv_nsec = 10000000 }; /* 10ms */
    struct timespec rem = { 0 };
    long ret = syscall2(SYS_nanosleep, (long)&req, (long)&rem);
    TEST_ASSERT(ret == 0 || ret == -EINTR, "nanosleep should succeed or be interrupted");
    return TEST_PASS;
}

static int test_nanosleep_zero(void) {
    struct timespec req = { .tv_sec = 0, .tv_nsec = 0 };
    struct timespec rem = { 0 };
    long ret = syscall2(SYS_nanosleep, (long)&req, (long)&rem);
    TEST_ASSERT_EQ(ret, 0, "nanosleep 0 should return immediately");
    return TEST_PASS;
}

static int test_nanosleep_invalid(void) {
    struct timespec req = { .tv_sec = 0, .tv_nsec = 1000000000 }; /* invalid: >= 1 sec */
    struct timespec rem = { 0 };
    long ret = syscall2(SYS_nanosleep, (long)&req, (long)&rem);
    TEST_ASSERT_EQ(ret, -EINVAL, "nanosleep invalid nsec should return -EINVAL");
    return TEST_PASS;
}

/* ===== clock_gettime ===== */

static int test_clock_gettime_realtime(void) {
    struct timespec tp = { 0 };
    long ret = syscall2(SYS_clock_gettime, CLOCK_REALTIME, (long)&tp);
    TEST_ASSERT_EQ(ret, 0, "clock_gettime REALTIME should succeed");
    TEST_ASSERT(tp.tv_sec >= 0, "tv_sec should be non-negative");
    return TEST_PASS;
}

static int test_clock_gettime_monotonic(void) {
    struct timespec tp = { 0 };
    long ret = syscall2(SYS_clock_gettime, CLOCK_MONOTONIC, (long)&tp);
    TEST_ASSERT_EQ(ret, 0, "clock_gettime MONOTONIC should succeed");
    TEST_ASSERT(tp.tv_sec >= 0, "tv_sec should be non-negative");
    return TEST_PASS;
}

static int test_clock_gettime_invalid(void) {
    struct timespec tp = { 0 };
    long ret = syscall2(SYS_clock_gettime, 999, (long)&tp);
    TEST_ASSERT_EQ(ret, -EINVAL, "clock_gettime invalid clock should return -EINVAL");
    return TEST_PASS;
}

/* ===== getuid / getgid ===== */

static int test_getuid_nonnegative(void) {
    long ret = syscall1(SYS_getuid, 0);
    TEST_ASSERT(ret >= 0, "getuid should return non-negative UID");
    return TEST_PASS;
}

static int test_getgid_nonnegative(void) {
    long ret = syscall1(SYS_getgid, 0);
    TEST_ASSERT(ret >= 0, "getgid should return non-negative GID");
    return TEST_PASS;
}

/* ===== arch_prctl ===== */

static int test_arch_prctl_get_fs(void) {
    uint64_t addr = 0;
    long ret = syscall2(SYS_arch_prctl, ARCH_GET_FS, (long)&addr);
    TEST_ASSERT(ret == 0 || ret == -EINVAL, "ARCH_GET_FS should work or return -EINVAL");
    return TEST_PASS;
}

static int test_arch_prctl_get_gs(void) {
    uint64_t addr = 0;
    long ret = syscall2(SYS_arch_prctl, ARCH_GET_GS, (long)&addr);
    TEST_ASSERT(ret == 0 || ret == -EINVAL, "ARCH_GET_GS should work or return -EINVAL");
    return TEST_PASS;
}

static int test_uname_basic(void) {
    struct utsname u;
    TEST_ASSERT_EQ(syscall1(SYS_uname, (long)&u), 0, "uname should succeed");
    TEST_ASSERT(strlen(u.sysname) > 0, "sysname should be set");
    TEST_ASSERT(strlen(u.release) > 0, "release should be set");
    TEST_ASSERT(strcmp(u.machine, "x86_64") == 0, "machine should be x86_64");
    return TEST_PASS;
}

static int test_uname_null(void) {
    TEST_ASSERT_EQ(syscall1(SYS_uname, 0), -EFAULT, "uname into NULL should return EFAULT");
    return TEST_PASS;
}

static int test_sysinfo_basic(void) {
    struct sysinfo si;
    TEST_ASSERT_EQ(syscall1(SYS_sysinfo, (long)&si), 0, "sysinfo should succeed");
    TEST_ASSERT(si.totalram > 0, "totalram should be nonzero");
    TEST_ASSERT(si.freeram <= si.totalram, "freeram should not exceed totalram");
    TEST_ASSERT_EQ(si.mem_unit, 1, "mem_unit should be 1 (bytes)");
    TEST_ASSERT(si.procs >= 1, "at least the caller should be counted");
    TEST_ASSERT(si.loads[0] < 100 << 16, "a load that can be");
    return TEST_PASS;
}

static int test_sysinfo_null(void) {
    TEST_ASSERT_EQ(syscall1(SYS_sysinfo, 0), -EFAULT, "sysinfo into NULL should return EFAULT");
    return TEST_PASS;
}

static int test_getrlimit_nofile(void) {
    struct rlimit rl;
    TEST_ASSERT_EQ(syscall2(SYS_getrlimit, RLIMIT_NOFILE, (long)&rl), 0, "getrlimit NOFILE should succeed");
    TEST_ASSERT(rl.rlim_cur > 0 && rl.rlim_cur <= rl.rlim_max, "NOFILE soft limit should be positive and <= hard");
    return TEST_PASS;
}

static int test_getrlimit_invalid_resource(void) {
    struct rlimit rl;
    TEST_ASSERT_EQ(syscall2(SYS_getrlimit, 999, (long)&rl), -EINVAL, "getrlimit unknown resource should return EINVAL");
    return TEST_PASS;
}

static int test_getrlimit_null(void) {
    TEST_ASSERT_EQ(syscall2(SYS_getrlimit, RLIMIT_NOFILE, 0), -EFAULT, "getrlimit into NULL should return EFAULT");
    return TEST_PASS;
}

static int test_setrlimit_roundtrip(void) {
    struct rlimit before, lower, after;
    TEST_ASSERT_EQ(syscall2(SYS_getrlimit, RLIMIT_NOFILE, (long)&before), 0, "getrlimit should succeed");
    lower = before;
    lower.rlim_cur = before.rlim_cur > 1 ? before.rlim_cur - 1 : before.rlim_cur;
    TEST_ASSERT_EQ(syscall2(SYS_setrlimit, RLIMIT_NOFILE, (long)&lower), 0, "setrlimit lowering soft limit should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_getrlimit, RLIMIT_NOFILE, (long)&after), 0, "getrlimit should succeed after set");
    TEST_ASSERT_EQ(after.rlim_cur, lower.rlim_cur, "soft limit should read back as set");
    TEST_ASSERT_EQ(syscall2(SYS_setrlimit, RLIMIT_NOFILE, (long)&before), 0, "restoring the original limit should succeed");
    return TEST_PASS;
}

static int test_limit_of_files(void)
{
    int status;
    pid_t pid = fork();

    if (pid == 0) {
        const struct rlimit few = { 5, 5 };
        int fds[2];

        for (int fd = 3; fd < 10; fd++)
            close(fd);
        dup2(1, 7);
        setrlimit(RLIMIT_NOFILE, &few);
        if (dup(1) != 3 || dup(1) != 4)
            _exit(1);
        if (dup(1) != -1 || errno != EMFILE || pipe(fds) != -1 || errno != EMFILE ||
            open("/", O_RDONLY) != -1 || errno != EMFILE)
            _exit(2);
        if (dup2(1, 5) != -1 || errno != EBADF || fcntl(1, F_DUPFD, 5) != -1 || errno != EINVAL)
            _exit(3);
        _exit(fcntl(7, F_GETFD) == 0 && close(4) == 0 && dup2(7, 4) == 4 ? 0 : 4);
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "no more files than the limit says");
    return TEST_PASS;
}

static int test_setrlimit_cur_above_max(void) {
    struct rlimit rl = { 10, 5 };
    TEST_ASSERT_EQ(syscall2(SYS_setrlimit, RLIMIT_NOFILE, (long)&rl), -EINVAL, "soft limit above hard limit should return EINVAL");
    return TEST_PASS;
}

static int test_setrlimit_raise_hard_eperm(void) {
    struct rlimit rl = { 1, RLIM_INFINITY };
    long rc;

    TEST_ASSERT_EQ(seteuid(1000), 0, "root may do it");
    rc = syscall2(SYS_setrlimit, RLIMIT_NOFILE, (long)&rl);
    TEST_ASSERT_EQ(seteuid(0), 0, "back to root");
    TEST_ASSERT_EQ(rc, -EPERM, "raising the hard limit should return EPERM");
    return TEST_PASS;
}

static void sig_test_handler(int sig) {
    (void)sig;
}

static int test_rt_sigaction_roundtrip(void) {
    struct kernel_sigaction act = { (uint64_t)(uintptr_t)sig_test_handler, SA_RESTART, 0, 0 };
    struct kernel_sigaction now = { 0, 0, 0, 0 };
    struct kernel_sigaction dfl = { SIGACT_DFL, 0, 0, 0 };
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGUSR1, (long)&act, 0, 8), 0, "rt_sigaction should accept a user handler");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGUSR1, 0, (long)&now, 8), 0, "rt_sigaction should report the disposition");
    TEST_ASSERT(now.sa_handler == act.sa_handler, "handler should read back as set");
    TEST_ASSERT(now.sa_flags == SA_RESTART, "flags should read back as set");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGUSR1, (long)&dfl, 0, 8), 0, "rt_sigaction should restore SIG_DFL");
    return TEST_PASS;
}

static int test_rt_sigaction_unblockable(void) {
    struct kernel_sigaction act = { SIGACT_IGN, 0, 0, 0 };
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGKILL, (long)&act, 0, 8), -EINVAL, "SIGKILL cannot be caught or ignored");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGSTOP, (long)&act, 0, 8), -EINVAL, "SIGSTOP cannot be caught or ignored");
    return TEST_PASS;
}

static int test_rt_sigaction_bad_signal(void) {
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, 0, 0, 0, 8), -EINVAL, "signal 0 is not valid");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, 65, 0, 0, 8), -EINVAL, "signal 65 is not valid");
    return TEST_PASS;
}

static int test_rt_sigaction_bad_sigsetsize(void) {
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGUSR1, 0, 0, 16), -EINVAL, "a sigset size other than 8 should return EINVAL");
    return TEST_PASS;
}

static int test_rt_sigaction_bad_handler(void) {
    struct kernel_sigaction act = { 0xffff800000000000ULL, 0, 0, 0 };
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigaction, SIGUSR1, (long)&act, 0, 8), -EINVAL, "a kernel address is not a valid handler");
    return TEST_PASS;
}

static int test_rt_sigprocmask_block_roundtrip(void) {
    sigset_t bit = 1ULL << (SIGUSR2 - 1);
    sigset_t old = 0, now = 0, restore;
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_BLOCK, (long)&bit, (long)&old, 8), 0, "SIG_BLOCK should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_BLOCK, 0, (long)&now, 8), 0, "a NULL set should only read the mask");
    TEST_ASSERT((now & bit) != 0, "SIGUSR2 should be blocked after SIG_BLOCK");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_UNBLOCK, (long)&bit, 0, 8), 0, "SIG_UNBLOCK should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_BLOCK, 0, (long)&now, 8), 0, "mask should be readable after unblock");
    TEST_ASSERT((now & bit) == 0, "SIGUSR2 should be unblocked after SIG_UNBLOCK");
    restore = old;
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_SETMASK, (long)&restore, 0, 8), 0, "SIG_SETMASK should restore the original mask");
    return TEST_PASS;
}

static int test_rt_sigprocmask_unblockable(void) {
    sigset_t old = 0, want = (1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)), now = ~0ULL;
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_BLOCK, 0, (long)&old, 8), 0, "reading the mask should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_SETMASK, (long)&want, 0, 8), 0, "SIG_SETMASK should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_BLOCK, 0, (long)&now, 8), 0, "reading the mask should succeed");
    TEST_ASSERT((now & want) == 0, "SIGKILL and SIGSTOP must never be blocked");
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, SIG_SETMASK, (long)&old, 0, 8), 0, "mask should be restored");
    return TEST_PASS;
}

static int test_rt_sigprocmask_bad_how(void) {
    sigset_t set = 0;
    TEST_ASSERT_EQ(syscall4(SYS_rt_sigprocmask, 99, (long)&set, 0, 8), -EINVAL, "an unknown how should return EINVAL");
    return TEST_PASS;
}

static int test_rt_sigpending_empty(void) {
    sigset_t pending = ~0ULL;
    TEST_ASSERT_EQ(syscall2(SYS_rt_sigpending, (long)&pending, 8), 0, "rt_sigpending should succeed");
    TEST_ASSERT_EQ(pending, 0, "nothing has been raised, so nothing should be pending");
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

/* A child that exits must not cut its parent's sleep short. */
static int test_sleep_survives_child_exit(void)
{
    struct timespec want = { 0, 300000000 }, before, after;
    int pid = fork();

    if (pid == 0) {
        struct timespec ts = { 0, 50000000 };

        nanosleep(&ts, NULL);
        _exit(0);
    }
    clock_gettime(CLOCK_MONOTONIC, &before);
    TEST_ASSERT_EQ(nanosleep(&want, NULL), 0, "nanosleep");
    clock_gettime(CLOCK_MONOTONIC, &after);
    TEST_ASSERT_EQ(waitpid(pid, NULL, 0), pid, "the child had exited");
    TEST_ASSERT_GE((after.tv_sec - before.tv_sec) * 1000 +
                       (after.tv_nsec - before.tv_nsec) / 1000000,
                   280, "the full time passed");
    return TEST_PASS;
}

/* Continuing a stopped process group, which is what a shell's fg does. */
static int test_continue_group(void)
{
    int status;
    int pid = fork();

    if (pid == 0) {
        setpgid(0, 0);
        kill(getpid(), SIGSTOP);
        _exit(7);
    }
    TEST_ASSERT_EQ(waitpid(pid, &status, WUNTRACED), pid, "wait for the stop");
    TEST_ASSERT(WIFSTOPPED(status), "the child stopped");
    TEST_ASSERT_EQ(kill(-pid, SIGCONT), 0, "continue its group");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait for the exit");
    TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 7,
                "the child ran on to its exit");
    return TEST_PASS;
}

static volatile int restart_hits;

static void on_restart(int sig)
{
    (void)sig;
    restart_hits++;
}

/* A handler with SA_RESTART does not make the interrupted call fail. */
static int test_sa_restart(void)
{
    struct timespec nap = { 0, 50000000 };
    int me = getpid();
    int status, pid;

    restart_hits = 0;
    signal(SIGUSR1, on_restart);
    pid = fork();
    if (pid == 0) {
        nanosleep(&nap, NULL);
        kill(me, SIGUSR1);
        nanosleep(&nap, NULL);
        _exit(5);
    }
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "waitpid is restarted");
    TEST_ASSERT_EQ(restart_hits, 1, "after the handler has run");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 5, "and still reports the child");
    signal(SIGUSR1, SIG_DFL);
    return TEST_PASS;
}

/* Being stopped and continued is not something a sleeping program notices. */
static int test_stop_during_sleep(void)
{
    struct timespec nap = { 0, 50000000 };
    int status;
    int pid = fork();

    if (pid == 0)
        _exit(nanosleep(&(struct timespec){ 0, 200000000 }, NULL) == 0 ? 0 : 1);
    nanosleep(&nap, NULL);
    kill(pid, SIGSTOP);
    TEST_ASSERT_EQ(waitpid(pid, &status, WUNTRACED), pid, "wait for the stop");
    TEST_ASSERT(WIFSTOPPED(status), "a sleeping child stops");
    kill(pid, SIGCONT);
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait for the exit");
    TEST_ASSERT_EQ(status, 0, "its sleep was not interrupted");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "fork_basic", test_fork_basic, false },
    { "tkill_self_and_errors", test_tkill_self_and_errors, false },
    { "nanosleep_interrupted_by_signal", test_nanosleep_interrupted_by_signal, false },
    { "wait4_interrupted_by_signal", test_wait4_interrupted_by_signal, false },
    { "blocking_read_interrupted_by_signal", test_blocking_read_interrupted_by_signal, false },
    { "sigaltstack_runs_on_alt", test_sigaltstack_runs_on_alt, false },
    { "siginfo_handlers", test_siginfo_handlers, false },
    { "wait4_stop_continue", test_wait4_stop_continue, false },
    { "waitid_exit", test_waitid_exit, false },
    { "waitid_signals", test_waitid_signals, false },
    { "waitid_errors", test_waitid_errors, false },
    { "fork_pid_values", test_fork_pid_values, false },
    { "wait4_no_children", test_wait4_no_children, false },
    { "wait4_wrong_pid", test_wait4_wrong_pid, false },
    { "wait4_bad_status_preserves_child", test_wait4_bad_status_preserves_child, false },
    { "execve_nonexistent", test_execve_nonexistent, false },
    { "execve_not_executable", test_execve_not_executable, false },
    { "execve_empty_env", test_execve_empty_env, false },
    { "execve_many_arguments", test_execve_many_arguments, false },
    { "execve_script", test_execve_script, false },
    { "getpgrp_libc", test_getpgrp_libc, false },
    { "setpgid_libc", test_setpgid_libc, false },
    { "setsid_child", test_setsid_child, false },
    { "getpid_positive", test_getpid_positive, false },
    { "getppid_positive", test_getppid_positive, false },
    { "gettid_positive", test_gettid_positive, false },
    { "clone_basic", test_clone_basic, false },
    { "pthread_create_join", test_pthread_create_join, false },
    { "thread_ends_process", test_thread_ends_process, false },
    { "kill_self", test_kill_self, false },
    { "kill_invalid_pid", test_kill_invalid_pid, false },
    { "kill_invalid_signal", test_kill_invalid_signal, false },
    { "getpgid_self", test_getpgid_self, false },
    { "setpgid_self", test_setpgid_self, false },
    { "setsid", test_setsid, false },
    { "nanosleep_basic", test_nanosleep_basic, false },
    { "nanosleep_zero", test_nanosleep_zero, false },
    { "nanosleep_invalid", test_nanosleep_invalid, false },
    { "clock_gettime_realtime", test_clock_gettime_realtime, false },
    { "uname_basic", test_uname_basic, false },
    { "uname_null", test_uname_null, false },
    { "sysinfo_basic", test_sysinfo_basic, false },
    { "sysinfo_null", test_sysinfo_null, false },
    { "rt_sigaction_roundtrip", test_rt_sigaction_roundtrip, false },
    { "rt_sigaction_unblockable", test_rt_sigaction_unblockable, false },
    { "rt_sigaction_bad_signal", test_rt_sigaction_bad_signal, false },
    { "rt_sigaction_bad_sigsetsize", test_rt_sigaction_bad_sigsetsize, false },
    { "rt_sigaction_bad_handler", test_rt_sigaction_bad_handler, false },
    { "rt_sigprocmask_block_roundtrip", test_rt_sigprocmask_block_roundtrip, false },
    { "rt_sigprocmask_unblockable", test_rt_sigprocmask_unblockable, false },
    { "rt_sigprocmask_bad_how", test_rt_sigprocmask_bad_how, false },
    { "rt_sigpending_empty", test_rt_sigpending_empty, false },
    { "signal_handler_runs_on_return", test_signal_handler_runs_on_return, false },
    { "signal_blocked_until_unblocked", test_signal_blocked_until_unblocked, false },
    { "wait4_unknown_option", test_wait4_unknown_option, false },
    { "wait4_stop_options_accepted", test_wait4_stop_options_accepted, false },
    { "signal_default_terminates", test_signal_default_terminates, false },
    { "kill_other_process_handler", test_kill_other_process_handler, false },
    { "kill_sigkill_other", test_kill_sigkill_other, false },
    { "fault_raises_sigsegv", test_fault_raises_sigsegv, false },
    { "signal_interrupts_busy_loop", test_signal_interrupts_busy_loop, false },
    { "getrlimit_nofile", test_getrlimit_nofile, false },
    { "getrlimit_invalid_resource", test_getrlimit_invalid_resource, false },
    { "getrlimit_null", test_getrlimit_null, false },
    { "setrlimit_roundtrip", test_setrlimit_roundtrip, false },
    { "limit_of_files", test_limit_of_files, false },
    { "setrlimit_cur_above_max", test_setrlimit_cur_above_max, false },
    { "setrlimit_raise_hard_eperm", test_setrlimit_raise_hard_eperm, false },
    { "clock_gettime_monotonic", test_clock_gettime_monotonic, false },
    { "clock_gettime_invalid", test_clock_gettime_invalid, false },
    { "getuid_nonnegative", test_getuid_nonnegative, false },
    { "getgid_nonnegative", test_getgid_nonnegative, false },
    { "arch_prctl_get_fs", test_arch_prctl_get_fs, false },
    { "arch_prctl_get_gs", test_arch_prctl_get_gs, false },
    {"sleep_survives_child_exit", test_sleep_survives_child_exit, false},
    {"continue_group", test_continue_group, false},
    {"sa_restart", test_sa_restart, false},
    {"stop_during_sleep", test_stop_during_sleep, false},
};

struct test_suite test_process_syscalls = {
    .name = "Process Syscalls",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
