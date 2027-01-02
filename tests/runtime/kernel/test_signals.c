/*
 * test_signals.c - signals and processes with more than one thread: what the
 * threads share, who gets a signal, stopping, SIGCHLD, and how a process ends.
 *
 * Each case runs in a child process, because it changes state that belongs to the
 * whole process. The child returns 0, or the number of the check that failed.
 */
#include "test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uapi/syscall.h>

#define CHECK(n, cond) do { if (!(cond)) return (n); } while (0)

static volatile int hits;
static volatile int hit_tid;
static volatile int ticks;
static volatile bool ready;
static struct siginfo_t last;
static int ends[2];

extern void sys_exit_group(int status) __attribute__((noreturn));
extern void sys_exit(int status) __attribute__((noreturn));

static void pause_ms(long ms)
{
    struct timespec ts = { ms / 1000, ms % 1000 * 1000000 };

    while (nanosleep(&ts, &ts) < 0)
        ;
}

static void on_signal(int sig, struct siginfo_t *info, void *context)
{
    (void)sig;
    (void)context;
    last = *info;
    hit_tid = gettid();
    hits++;
}

static void handle(int sig, unsigned flags)
{
    struct sigaction act = { 0 };

    act.sa_sigaction = on_signal;
    act.sa_flags = SA_SIGINFO | flags;
    sigaction(sig, &act, NULL);
}

static void block(int how, int sig)
{
    sigset_t set;

    sigemptyset(&set);
    sigaddset(&set, sig);
    sigprocmask(how, &set, NULL);
}

/* Run a case in a child and return its wait status. */
static int in_child(int (*body)(void))
{
    int status = -1;
    int pid = fork();

    if (pid == 0)
        _exit(body());
    waitpid(pid, &status, 0);
    return status;
}

#define THREADED_CASE(name)                                                   \
    static int test_##name(void)                                              \
    {                                                                         \
        TEST_ASSERT_EQ(in_child(name), 0, "exit code << 8 is the check");     \
        return TEST_PASS;                                                     \
    }

/* ------------------------------------------------- sharing and delivery ---- */

static void *install_handler(void *arg)
{
    handle(SIGUSR1, 0);
    return arg;
}

static void *sleeper(void *arg)
{
    pause_ms(5000);
    return arg;
}

static void *blocks_usr1(void *arg)
{
    block(SIG_BLOCK, SIGUSR1);
    ready = true;
    pause_ms(5000);
    return arg;
}

static int shared_actions(void)
{
    pthread_t t;

    CHECK(1, pthread_create(&t, NULL, install_handler, NULL) == 0);
    CHECK(2, pthread_join(t, NULL) == 0);
    kill(getpid(), SIGUSR1);
    CHECK(3, hits == 1);
    return 0;
}

/* A signal to a process or a group is delivered once, to a thread that does not
 * block it. */
static int one_delivery(void)
{
    pthread_t t[2];

    setpgid(0, 0);
    handle(SIGUSR1, 0);
    pthread_create(&t[0], NULL, sleeper, NULL);
    pthread_create(&t[1], NULL, blocks_usr1, NULL);
    pause_ms(30);
    kill(getpid(), SIGUSR1);
    pause_ms(30);
    CHECK(1, hits == 1);
    kill(-getpid(), SIGUSR1);
    pause_ms(30);
    CHECK(2, hits == 2);

    block(SIG_BLOCK, SIGUSR1);
    kill(getpid(), SIGUSR1);
    pause_ms(30);
    CHECK(3, hits == 3);
    CHECK(4, hit_tid != getpid());
    return 0;
}

static void *unblocks_usr1(void *arg)
{
    pause_ms(50);
    block(SIG_UNBLOCK, SIGUSR1);
    return arg;
}

/* While every thread blocks it, it is pending, and the first to unblock it takes
 * it. */
static int pending_for_process(void)
{
    sigset_t set;
    pthread_t t;

    handle(SIGUSR1, 0);
    block(SIG_BLOCK, SIGUSR1);
    pthread_create(&t, NULL, unblocks_usr1, NULL);
    kill(getpid(), SIGUSR1);
    CHECK(1, hits == 0);
    sigpending(&set);
    CHECK(2, sigismember(&set, SIGUSR1));
    pthread_join(t, NULL);
    CHECK(3, hits == 1 && hit_tid != getpid());
    sigpending(&set);
    CHECK(4, !sigismember(&set, SIGUSR1));

    /* Ignoring a signal drops it. */
    kill(getpid(), SIGUSR1);
    signal(SIGUSR1, SIG_IGN);
    handle(SIGUSR1, 0);
    block(SIG_UNBLOCK, SIGUSR1);
    CHECK(5, hits == 1);
    return 0;
}

static void *tkill_target(void *arg)
{
    *(volatile int *)arg = gettid();
    while (!hits)
        pause_ms(10);
    return NULL;
}

static int thread_directed(void)
{
    volatile int tid = 0;
    pthread_t t;

    handle(SIGUSR1, 0);
    pthread_create(&t, NULL, tkill_target, (void *)&tid);
    while (!tid)
        pause_ms(10);
    tkill(tid, SIGUSR1);
    pthread_join(t, NULL);
    CHECK(1, hits == 1 && hit_tid == tid);
    CHECK(2, last.si_code == SI_TKILL && last.si_pid == getpid());
    raise(SIGUSR1);
    CHECK(3, hits == 2 && hit_tid == getpid());
    return 0;
}

static int realtime_queue(void)
{
    union sigval value = { .sival_int = 0 };
    int sent = 0;

    handle(SIGRTMIN + 1, 0);
    block(SIG_BLOCK, SIGRTMIN + 1);
    while (sigqueue(getpid(), SIGRTMIN + 1, value) == 0)
        value.sival_int = ++sent;
    CHECK(1, errno == EAGAIN);
    CHECK(2, sent == 32);
    /* kill() has no way to fail like that. */
    CHECK(3, kill(getpid(), SIGRTMIN + 1) == 0);
    block(SIG_UNBLOCK, SIGRTMIN + 1);
    CHECK(4, hits == sent);
    CHECK(5, last.si_value.sival_int == 0 || last.si_value.sival_int == sent - 1);

    /* A standard signal carries a value as well, but only the first one. */
    handle(SIGUSR1, 0);
    block(SIG_BLOCK, SIGUSR1);
    value.sival_int = 7;
    sigqueue(getpid(), SIGUSR1, value);
    value.sival_int = 8;
    sigqueue(getpid(), SIGUSR1, value);
    block(SIG_UNBLOCK, SIGUSR1);
    CHECK(6, hits == sent + 1 && last.si_value.sival_int == 7);
    return 0;
}

/* -------------------------------------------------------------- stopping ---- */

static void *ticker(void *arg)
{
    for (;;) {
        ticks++;
        write(ends[1], "", 1);
        pause_ms(10);
    }
    return arg;
}

static int drain(void)
{
    static char bytes[4096];

    return (int)read(ends[0], bytes, sizeof(bytes));
}

/* A stop reaches every thread, the parent hears of it once, and all go on. */
static int stop_all_threads(void)
{
    int status;
    int pid;

    pipe(ends);
    pid = fork();
    if (pid == 0) {
        pthread_t t[2];

        pthread_create(&t[0], NULL, ticker, NULL);
        pthread_create(&t[1], NULL, sleeper, NULL);
        for (;;)
            pause_ms(1000);
    }
    pause_ms(50);
    kill(pid, SIGSTOP);
    CHECK(1, waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status));
    CHECK(2, WSTOPSIG(status) == SIGSTOP);
    CHECK(3, waitpid(pid, &status, WUNTRACED | WNOHANG) == 0);
    drain();
    write(ends[1], "", 1);
    pause_ms(60);
    CHECK(4, drain() == 1);

    kill(pid, SIGCONT);
    CHECK(5, waitpid(pid, &status, WCONTINUED) == pid && WIFCONTINUED(status));
    pause_ms(60);
    CHECK(6, drain() > 1);

    kill(pid, SIGSTOP);
    CHECK(7, waitpid(pid, &status, WUNTRACED) == pid);
    kill(pid, SIGKILL);
    CHECK(8, waitpid(pid, &status, 0) == pid && WIFSIGNALED(status));
    CHECK(9, WTERMSIG(status) == SIGKILL);
    return 0;
}

/* --------------------------------------------------------------- SIGCHLD ---- */

static int child_signal(void)
{
    int status;
    int pid;

    handle(SIGCHLD, 0);
    pid = fork();
    if (pid == 0) {
        pause_ms(30);
        _exit(9);
    }
    /* Not interrupted, although there is no SA_RESTART. */
    CHECK(1, waitpid(pid, &status, 0) == pid);
    CHECK(2, hits == 1 && last.si_pid == pid);
    CHECK(3, last.si_code == CLD_EXITED && last.si_status == 9);

    pid = fork();
    if (pid == 0)
        for (;;)
            pause_ms(1000);
    kill(pid, SIGSTOP);
    waitpid(pid, &status, WUNTRACED);
    CHECK(4, hits == 2 && last.si_code == CLD_STOPPED);
    kill(pid, SIGCONT);
    CHECK(5, hits == 3 && last.si_code == CLD_CONTINUED);

    handle(SIGCHLD, SA_NOCLDSTOP);
    kill(pid, SIGSTOP);
    waitpid(pid, &status, WUNTRACED);
    CHECK(6, hits == 3);
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    CHECK(7, hits == 4 && last.si_code == CLD_KILLED &&
             last.si_status == SIGKILL);
    return 0;
}

/* A parent that ignores SIGCHLD has no zombies. */
static int children_ignored(void)
{
    int pid;

    signal(SIGCHLD, SIG_IGN);
    pid = fork();
    if (pid == 0) {
        pause_ms(20);
        _exit(0);
    }
    CHECK(1, waitpid(-1, NULL, 0) == -1 && errno == ECHILD);
    CHECK(2, kill(pid, 0) == -1 && errno == ESRCH);
    return 0;
}

/* ------------------------------------------------- the life of a process ---- */

static void *forks(void *arg)
{
    int pid = fork();

    if (pid == 0) {
        pause_ms(30);
        _exit(4);
    }
    *(int *)arg = pid;
    return NULL;
}

/* A child belongs to the process, not to the thread that created it. */
static int children_of_process(void)
{
    int pid = 0, status;
    pthread_t t;

    pthread_create(&t, NULL, forks, &pid);
    pause_ms(10);
    /* The thread itself is no child. */
    CHECK(1, waitpid(-1, &status, 0) == pid && WEXITSTATUS(status) == 4);
    CHECK(2, waitpid(-1, &status, 0) == -1 && errno == ECHILD);
    CHECK(3, pthread_join(t, NULL) == 0);
    return 0;
}

static void *exits_later(void *arg)
{
    pause_ms(80);
    _exit((int)(uintptr_t)arg);
}

/* The process outlives its main thread. */
static int main_thread_leaves(void)
{
    int status;
    int pid = fork();

    if (pid == 0) {
        pthread_t t;

        pthread_create(&t, NULL, exits_later, (void *)5);
        sys_exit(1);
    }
    pause_ms(40);
    CHECK(1, waitpid(pid, &status, WNOHANG) == 0);
    CHECK(2, kill(pid, 0) == 0);
    CHECK(3, waitpid(pid, &status, 0) == pid);
    CHECK(4, WIFEXITED(status) && WEXITSTATUS(status) == 5);
    return 0;
}

/* execve ends the other threads. */
static int exec_ends_threads(void)
{
    char *argv[] = { "true", NULL };
    char *envp[] = { NULL };
    int status, pid;
    char c;

    pipe(ends);
    pid = fork();
    if (pid == 0) {
        pthread_t t;

        pthread_create(&t, NULL, sleeper, NULL);
        pthread_create(&t, NULL, exits_later, (void *)3);
        pause_ms(20);
        close(ends[0]);
        close(ends[1]);
        execve("/bin/true", argv, envp);
        _exit(1);
    }
    close(ends[1]);
    CHECK(1, waitpid(pid, &status, 0) == pid && status == 0);
    CHECK(2, read(ends[0], &c, 1) == 0);
    return 0;
}

static void *waits_for_lock(void *arg)
{
    pthread_mutex_lock(arg);
    return NULL;
}

/* A program that waits for a lock or a thread can be interrupted and stopped. */
static int signal_during_lock(void)
{
    int status;
    int pid = fork();

    if (pid == 0) {
        static pthread_mutex_t lock;
        pthread_t t;

        pthread_mutex_init(&lock, NULL);
        pthread_mutex_lock(&lock);
        pthread_create(&t, NULL, waits_for_lock, &lock);
        pthread_join(t, NULL);
        _exit(1);
    }
    pause_ms(40);
    kill(pid, SIGTSTP);
    CHECK(1, waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status));
    kill(pid, SIGCONT);
    pause_ms(20);
    kill(pid, SIGINT);
    CHECK(2, waitpid(pid, &status, 0) == pid && WIFSIGNALED(status));
    CHECK(3, WTERMSIG(status) == SIGINT);
    return 0;
}

/* Every way a process can end gives back what it had. */
static void end_processes(int rounds)
{
    for (int i = 0; i < rounds; i++) {
        int pid = fork();

        if (pid == 0) {
            pthread_t t;

            pthread_create(&t, NULL, sleeper, NULL);
            if (i % 3 == 0)
                kill(getpid(), SIGKILL);
            if (i % 3 == 1)
                sys_exit_group(0);
            pthread_create(&t, NULL, install_handler, NULL);
            pthread_join(t, NULL);
            _exit(0);
        }
        waitpid(pid, NULL, 0);
    }
}

static int no_leak(void)
{
    struct sysinfo before, after;

    signal(SIGCHLD, SIG_IGN);
    end_processes(6);
    signal(SIGCHLD, SIG_DFL);
    end_processes(6);
    sysinfo(&before);
    end_processes(45);
    signal(SIGCHLD, SIG_IGN);
    end_processes(45);
    sysinfo(&after);
    /* 90 processes; one page lost by each would be 360 KiB. */
    CHECK(1, after.freeram + 128 * 1024 >= before.freeram);
    return 0;
}

static int calls_abort(void)
{
    signal(SIGABRT, SIG_IGN);
    block(SIG_BLOCK, SIGABRT);
    abort();
}

static int test_abort(void)
{
    int status = in_child(calls_abort);

    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT,
                "abort() ends the program with SIGABRT");
    return TEST_PASS;
}

THREADED_CASE(shared_actions)
THREADED_CASE(one_delivery)
THREADED_CASE(pending_for_process)
THREADED_CASE(thread_directed)
THREADED_CASE(realtime_queue)
THREADED_CASE(stop_all_threads)
THREADED_CASE(child_signal)
THREADED_CASE(children_ignored)
THREADED_CASE(children_of_process)
THREADED_CASE(main_thread_leaves)
THREADED_CASE(exec_ends_threads)
THREADED_CASE(signal_during_lock)
THREADED_CASE(no_leak)

/* Handlers that come at any time leave no trace in the registers. */
static void use_registers(int sig)
{
    (void)sig;
    hits++;
    asm volatile("pcmpeqd %%xmm0, %%xmm0\n\tpcmpeqd %%xmm9, %%xmm9\n\tfldpi\n\t"
                 "mov $1, %%ecx\n\tmov $1, %%r11d" : : : "rcx", "r11", "xmm0", "xmm9");
}

/* Returns 0 if the registers keep their values for a while. */
static long spin_with_registers(void)
{
    unsigned long value = 0x123456789ABCDEF0, left = 4000000;
    long wrong;

    asm volatile("movq %[value], %%rcx\n\t"
                 "movq %[value], %%r11\n\t"
                 "movq %[value], %%xmm0\n\t"
                 "movq %[value], %%xmm9\n\t"
                 "xorl %k[wrong], %k[wrong]\n"
                 "1:\tcmpq %[value], %%rcx\n\tjne 2f\n\t"
                 "cmpq %[value], %%r11\n\tjne 2f\n\t"
                 "movq %%xmm0, %%rax\n\tcmpq %[value], %%rax\n\tjne 2f\n\t"
                 "movq %%xmm9, %%rax\n\tcmpq %[value], %%rax\n\tjne 2f\n\t"
                 "decq %[left]\n\tjnz 1b\n\tjmp 3f\n"
                 "2:\tincl %k[wrong]\n3:"
                 : [wrong] "=&r" (wrong), [left] "+&r" (left)
                 : [value] "r" (value)
                 : "rax", "rcx", "r11", "xmm0", "xmm9", "cc");
    return wrong;
}

static int registers_child(void)
{
    const struct itimerval often = { { 0, 10000 }, { 0, 10000 } };
    volatile long double x87 = 3;

    signal(SIGALRM, use_registers);
    hits = 0;
    setitimer(ITIMER_REAL, &often, NULL);
    for (int i = 0; hits < 20 && i < 1000; i++)
        CHECK(1, spin_with_registers() == 0);
    CHECK(2, hits >= 20);
    CHECK(3, x87 * x87 == 9);
    return 0;
}

static int test_handler_keeps_registers(void)
{
    int status;
    pid_t pid = fork();

    if (pid == 0)
        _exit(registers_child());
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "what a handler does to registers ends with it");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "signal_shared_actions", test_shared_actions, false },
    { "signal_one_delivery", test_one_delivery, false },
    { "signal_pending_for_process", test_pending_for_process, false },
    { "signal_thread_directed", test_thread_directed, false },
    { "signal_realtime_queue", test_realtime_queue, false },
    { "signal_stop_all_threads", test_stop_all_threads, false },
    { "signal_child", test_child_signal, false },
    { "signal_handler_keeps_registers", test_handler_keeps_registers, false },
    { "signal_children_ignored", test_children_ignored, false },
    { "process_children", test_children_of_process, false },
    { "process_main_thread_leaves", test_main_thread_leaves, false },
    { "process_exec_ends_threads", test_exec_ends_threads, false },
    { "process_signal_during_lock", test_signal_during_lock, false },
    { "process_no_leak", test_no_leak, false },
    { "process_abort", test_abort, false },
};

struct test_suite test_signals = {
    .name = "Signals and Threads",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
