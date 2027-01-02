/*
 * test_limits.c - setrlimit(2): that a process gets no more than its limits say.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PAGE 4096ul
#define MIB  (1ul << 20)
#define FILE_NAME "/tmp/limit_test"

/* What a check in a child is about that fails: its line is the exit status. */
#define NEED(ok) do { if (!(ok)) _exit(__LINE__ % 250 + 1); } while (0)

/* Run it in a process of its own, as limits stay. Returns the status of wait(). */
static int in_child(void (*function)(void))
{
    int status = -1;
    pid_t pid = fork();

    if (!pid) {
        function();
        _exit(0);
    }
    waitpid(pid, &status, 0);
    return status;
}

static void limit(int resource, rlim_t soft)
{
    NEED(!setrlimit(resource, &(struct rlimit){ soft, RLIM_INFINITY }));
}

static void *map(size_t size, int protection)
{
    return mmap(NULL, size, protection, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

static void become_user(void)
{
    NEED(!setgid(4321) && !setuid(4321));
}

/* ------------------------------------------------------------------- memory ----- */

/* A line of /proc/self/status, in bytes. */
static unsigned long status_of(const char *name)
{
    FILE *f = fopen("/proc/self/status", "r");
    unsigned long kib = 0;
    char line[128];

    NEED(f);
    while (!kib && fgets(line, sizeof(line), f))
        if (!strncmp(line, name, strlen(name)))
            kib = strtoul(line + strlen(name), NULL, 10);
    fclose(f);
    NEED(kib);
    return kib << 10;
}

static void address_space(void)
{
    char *p, *old_break = sbrk(0);

    limit(RLIMIT_AS, status_of("VmSize:") + 4 * MIB);
    NEED(map(8 * MIB, PROT_NONE) == MAP_FAILED && errno == ENOMEM);
    p = map(3 * MIB, PROT_READ);
    NEED(p != MAP_FAILED);
    NEED(mremap(p, 3 * MIB, 6 * MIB, MREMAP_MAYMOVE) == MAP_FAILED && errno == ENOMEM);
    NEED(sbrk(2 * MIB) == (void *)-1 && sbrk(0) == old_break);
    NEED(!malloc(20 * MIB) && errno == ENOMEM);
    /* What is replaced does not count twice. */
    NEED(mmap(p, 3 * MIB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1,
              0) == p);
    NEED(!munmap(p, 3 * MIB) && map(3 * MIB, PROT_READ) != MAP_FAILED);
}

static void data(void)
{
    char *p = map(8 * MIB, PROT_READ);

    limit(RLIMIT_DATA, status_of("VmData:") + 4 * MIB);
    NEED(p != MAP_FAILED);
    NEED(map(8 * MIB, PROT_READ | PROT_WRITE) == MAP_FAILED && errno == ENOMEM);
    NEED(mprotect(p, 8 * MIB, PROT_READ | PROT_WRITE) < 0 && errno == ENOMEM);
    NEED(!mprotect(p, MIB, PROT_READ | PROT_WRITE));
    NEED(!mprotect(p, MIB, PROT_READ | PROT_WRITE));
    NEED(map(8 * MIB, PROT_READ) != MAP_FAILED);
}

static __attribute__((noinline)) int use_stack(int kib)
{
    volatile char here[1024];

    here[0] = (char)kib;
    return kib ? use_stack(kib - 1) + here[0] : 0;
}

static void small_stack(void)
{
    limit(RLIMIT_STACK, 512 << 10);
    use_stack(300);
    use_stack(1000);
}

/* The stack of a new program is as large as the limit. It ends at 0x7ffffffff000. */
static void large_stack(void)
{
    limit(RLIMIT_STACK, 32 * MIB);
    execl("/bin/grep", "grep", "-q", "^7ffffdfff000-7ffffffff000 rw", "/proc/self/maps", NULL);
    _exit(1);
}

static void locked_memory(void)
{
    char *p = map(4 * PAGE, PROT_READ | PROT_WRITE), *more;

    limit(RLIMIT_MEMLOCK, 4 * PAGE);
    NEED(!mlock(p, 4 * PAGE) && !munlock(p, 4 * PAGE));
    become_user();
    NEED(!mlock(p, 3 * PAGE) && !mlock(p, 3 * PAGE) && status_of("VmLck:") == 3 * PAGE);
    more = map(2 * PAGE, PROT_READ | PROT_WRITE);
    NEED(mlock(more, 2 * PAGE) < 0 && errno == EAGAIN);
    NEED(!mlock(more, PAGE));
    NEED(!munlock(p, 2 * PAGE) && !mlock(more, 2 * PAGE));
    NEED(mlock((void *)0x1000, PAGE) < 0 && errno == ENOMEM);
}

static int test_memory(void)
{
    TEST_ASSERT_EQ(in_child(address_space), 0, "RLIMIT_AS");
    TEST_ASSERT_EQ(in_child(data), 0, "RLIMIT_DATA");
    TEST_ASSERT_EQ(in_child(locked_memory), 0, "RLIMIT_MEMLOCK");
    TEST_ASSERT_EQ(in_child(small_stack) & 0x7f, SIGSEGV, "a stack larger than its limit");
    TEST_ASSERT_EQ(in_child(large_stack), 0, "a program with a large stack");
    return TEST_PASS;
}

/* -------------------------------------------------------------------- files ----- */

static volatile sig_atomic_t signals;

static void count_signal(int sig)
{
    (void)sig;
    signals++;
}

static void file_size(void)
{
    static char text[1000];
    int fd = open(FILE_NAME, O_CREAT | O_TRUNC | O_RDWR, 0600);

    signal(SIGXFSZ, count_signal);
    limit(RLIMIT_FSIZE, 1500);
    NEED(write(fd, text, 1000) == 1000 && write(fd, text, 1000) == 500 && !signals);
    NEED(write(fd, text, 1) < 0 && errno == EFBIG && signals == 1);
    NEED(write(fd, text, 0) == 0 && signals == 1);
    NEED(pwrite(fd, text, 10, 3000) < 0 && errno == EFBIG && signals == 2);
    NEED(pwrite(fd, text, 10, 100) == 10);
    NEED(ftruncate(fd, 2000) < 0 && errno == EFBIG && signals == 3);
    NEED(truncate(FILE_NAME, 2000) < 0 && errno == EFBIG && signals == 4);
    NEED(posix_fallocate(fd, 0, 2000) == EFBIG && signals == 5);
    NEED(!ftruncate(fd, 1200) && lseek(fd, 0, SEEK_END) == 1200);
    /* Only files have a size. */
    close(fd);
    fd = open("/dev/null", O_WRONLY);
    limit(RLIMIT_FSIZE, 0);
    NEED(write(fd, text, 1000) == 1000);
}

static void file_size_default(void)
{
    int fd = open(FILE_NAME, O_CREAT | O_TRUNC | O_RDWR, 0600);

    limit(RLIMIT_FSIZE, 0);
    write(fd, "x", 1);
}

static int test_file_size(void)
{
    int status = in_child(file_size);

    unlink(FILE_NAME);
    TEST_ASSERT_EQ(status, 0, "RLIMIT_FSIZE");
    status = in_child(file_size_default);
    unlink(FILE_NAME);
    TEST_ASSERT_EQ(status & 0x7f, SIGXFSZ, "ends the program without a handler");
    return TEST_PASS;
}

/* ---------------------------------------------------------- processes and time ----- */

static void *do_nothing(void *argument)
{
    return argument;
}

static void processes(void)
{
    pid_t children[3];
    pthread_t thread;
    int pipes[2];

    NEED(!pipe(pipes));
    limit(RLIMIT_NPROC, 3);
    /* Not for root. */
    for (int i = 0; i < 5; i++)
        NEED(!in_child(become_user));
    become_user();
    for (int i = 0; i < 3; i++) {
        children[i] = fork();
        if (!children[i]) {
            char c;

            close(pipes[1]);
            read(pipes[0], &c, 1);
            _exit(0);
        }
    }
    NEED(children[0] > 0 && children[1] > 0 && children[2] < 0);
    NEED(pthread_create(&thread, NULL, do_nothing, NULL) == EAGAIN);
    close(pipes[1]);
    NEED(wait(NULL) > 0);
    NEED(!pthread_create(&thread, NULL, do_nothing, NULL) && !pthread_join(thread, NULL));
}

static void burn(void)
{
    for (;;)
        asm volatile("pause");
}

static void cpu_time(void)
{
    struct timespec used;

    signal(SIGXCPU, count_signal);
    NEED(!setrlimit(RLIMIT_CPU, &(struct rlimit){ 1, 3 }));
    while (!signals)
        ;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &used);
    NEED(used.tv_sec == 1);
}

static void no_cpu_time(void)
{
    NEED(!setrlimit(RLIMIT_CPU, &(struct rlimit){ 0, 0 }));
    burn();
}

static int test_processes(void)
{
    TEST_ASSERT_EQ(in_child(processes), 0, "RLIMIT_NPROC");
    TEST_ASSERT_EQ(in_child(cpu_time), 0, "the soft RLIMIT_CPU");
    TEST_ASSERT_EQ(in_child(no_cpu_time) & 0x7f, SIGKILL, "the hard RLIMIT_CPU");
    return TEST_PASS;
}

/* -------------------------------------------------------------------- the rest ----- */

static void pending_signals(void)
{
    const int sig = SIGRTMIN + 1;
    sigset_t set;

    sigemptyset(&set);
    sigaddset(&set, sig);
    sigprocmask(SIG_BLOCK, &set, NULL);
    limit(RLIMIT_SIGPENDING, 3);
    become_user();
    for (int i = 0; i < 3; i++)
        NEED(!sigqueue(getpid(), sig, (union sigval){ .sival_int = i }));
    NEED(sigqueue(getpid(), sig, (union sigval){ .sival_int = 3 }) < 0 && errno == EAGAIN);
    NEED(sigwaitinfo(&set, NULL) == sig);
    NEED(!sigqueue(getpid(), sig, (union sigval){ .sival_int = 4 }));
}

static void *set_limit(void *argument)
{
    limit(RLIMIT_FSIZE, 12345);
    return argument;
}

static void of_process(void)
{
    struct rlimit now;
    pthread_t thread;
    pid_t child;

    NEED(!pthread_create(&thread, NULL, set_limit, NULL) && !pthread_join(thread, NULL));
    NEED(!getrlimit(RLIMIT_FSIZE, &now) && now.rlim_cur == 12345);
    child = fork();
    if (!child) {
        NEED(!prctl(PR_SET_PDEATHSIG, SIGKILL));
        NEED(!getrlimit(RLIMIT_FSIZE, &now) && now.rlim_cur == 12345);
        pause();
    }
    NEED(!prlimit(child, RLIMIT_FSIZE, &(struct rlimit){ 1, 2 }, &now) && now.rlim_cur == 12345);
    NEED(!prlimit(child, RLIMIT_FSIZE, NULL, &now) && now.rlim_cur == 1 && now.rlim_max == 2);
    NEED(!getrlimit(RLIMIT_FSIZE, &now) && now.rlim_cur == 12345);
    become_user();
    NEED(prlimit(child, RLIMIT_FSIZE, NULL, &now) < 0 && errno == EPERM);
    NEED(prlimit(getpid(), RLIMIT_FSIZE, &(struct rlimit){ 1, 2 }, NULL) == 0);
    NEED(prlimit(0, RLIMIT_FSIZE, &(struct rlimit){ 1, 3 }, NULL) < 0 && errno == EPERM);
    NEED(prlimit(99999, RLIMIT_FSIZE, NULL, &now) < 0 && errno == ESRCH);
}

static int test_changing(void)
{
    TEST_ASSERT_EQ(in_child(pending_signals), 0, "RLIMIT_SIGPENDING");
    TEST_ASSERT_EQ(in_child(of_process), 0, "limits are of the process");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "limits_of_memory", test_memory, false },
    { "limits_of_file_size", test_file_size, false },
    { "limits_of_processes_and_time", test_processes, false },
    { "limits_and_who_changes_them", test_changing, false },
};

struct test_suite test_limits = {
    .name = "Limits",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
