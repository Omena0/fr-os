/*
 * bench.c - how long the things take that programs ask of a system.
 *
 * It uses only what POSIX has, so the same source runs on Linux, and tools/bench.py compares
 * the two. Each measurement repeats an operation until that takes a while, does this a few times,
 * and shows the fastest: whatever disturbs it can only make it slower.
 */
#include <args.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS 5
#define BLOCK (64 * 1024)
#define FILE_BYTES (8 * 1024 * 1024)
#define PAGE 4096

struct benchmark {
    const char *name;
    void (*run)(long times);
    long bytes;                 /* of one operation, if it is the speed that matters */
    bool files;                 /* happens in `directory` */
};

static const char *directory = "/tmp";
static const char *disk;
static const char *only;
static long round_ms = 40;
static char block[BLOCK];
static volatile uint64_t sink;  /* so that the compiler cannot leave anything out */

static void fail(const char *what)
{
    perror(what);
    exit(1);
}

static int check(int result, const char *what)
{
    if (result < 0)
        fail(what);
    return result;
}

static uint64_t now(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000000000u + (uint64_t)time.tv_nsec;
}

/* What a benchmark does before start() and after stop() does not count. Without them, all does. */
static uint64_t started, stopped;

static void start(void)
{
    started = now();
}

static void stop(void)
{
    stopped = now();
}

/* ---- the processor: has to be the same everywhere, or nothing else can be compared ---- */

static void compute(long times)
{
    uint64_t x = 88172645463325252u;
    while (times--)
        for (int i = 0; i < 1000; i++) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
        }
    sink = x;
}

/* ---- system calls ---- */

static void call_getppid(long times)
{
    while (times--)
        sink = (uint64_t)getppid();
}

static void call_clock(long times)
{
    while (times--)
        sink = now();
}

static void read_zero(long times)
{
    int fd = check(open("/dev/zero", O_RDONLY), "/dev/zero");
    char byte;
    while (times--)
        check((int)read(fd, &byte, 1), "read");
    close(fd);
}

static void on_signal(int number)
{
    sink = (uint64_t)number;
}

static void signals(long times)
{
    signal(SIGUSR1, on_signal);
    while (times--)
        raise(SIGUSR1);
}

/* ---- processes ---- */

static void finish(pid_t pid)
{
    int status;
    check(waitpid(pid, &status, 0), "waitpid");
    if (status) {
        fprintf(stderr, "bench: a child failed\n");
        exit(1);
    }
}

static void forks(long times)
{
    while (times--) {
        pid_t pid = check(fork(), "fork");
        if (!pid)
            _exit(0);
        finish(pid);
    }
}

static void execs(long times)
{
    while (times--) {
        pid_t pid = check(fork(), "fork");
        if (!pid) {
            execl("/proc/self/exe", "bench", "--nothing", (char *)NULL);
            _exit(1);
        }
        finish(pid);
    }
}

static void *nothing(void *argument)
{
    return argument;
}

static void threads(long times)
{
    while (times--) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, nothing, NULL) || pthread_join(thread, NULL))
            fail("pthread_create");
    }
}

/* A byte goes to another process and back: two switches, and two reads and writes each. */
static void switches(long times)
{
    int there[2], back[2];
    char byte = 0;
    check(pipe(there), "pipe");
    check(pipe(back), "pipe");
    pid_t pid = check(fork(), "fork");
    if (!pid) {
        close(there[1]);
        while (read(there[0], &byte, 1) == 1)
            if (write(back[1], &byte, 1) != 1)
                _exit(1);
        _exit(0);
    }
    close(there[0]);
    close(back[1]);
    start();
    while (times--)
        if (write(there[1], &byte, 1) != 1 || read(back[0], &byte, 1) != 1)
            fail("pipe");
    stop();
    close(there[1]);
    finish(pid);
    close(back[0]);
}

static void pipe_speed(long times)
{
    int ends[2];
    check(pipe(ends), "pipe");
    pid_t pid = check(fork(), "fork");
    if (!pid) {
        close(ends[1]);
        while (read(ends[0], block, sizeof(block)) > 0)
            ;
        _exit(0);
    }
    close(ends[0]);
    while (times--)
        if (write(ends[1], block, sizeof(block)) != (ssize_t)sizeof(block))
            fail("pipe");
    close(ends[1]);
    finish(pid);
}

/* ---- memory ---- */

static void *map(size_t size)
{
    void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
        fail("mmap");
    return memory;
}

static void maps(long times)
{
    while (times--)
        munmap(map(PAGE), PAGE);
}

static void page_faults(long times)
{
    const long pages = 256;
    while (times > 0) {
        long count = times < pages ? times : pages;
        char *memory = map((size_t)pages * PAGE);
        for (long i = 0; i < count; i++)
            memory[i * PAGE] = 1;
        munmap(memory, (size_t)pages * PAGE);
        times -= count;
    }
}

static void copies(long times)
{
    static char target[BLOCK];
    while (times--) {
        memcpy(target, block, sizeof(block));
        sink = (uint64_t)target[times % BLOCK];
    }
}

static void mallocs(long times)
{
    void *held[64] = { 0 };
    for (long i = 0; i < times; i++) {
        void **slot = &held[i * 7 % 64];
        free(*slot);
        *slot = malloc((size_t)(16 + i % 32 * 16));
        if (!*slot)
            fail("malloc");
        *(char *)*slot = 1;
    }
    for (int i = 0; i < 64; i++)
        free(held[i]);
}

/* ---- files ---- */

static const char *file_path(const char *name)
{
    static char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/bench-%s-%d", directory, name, (int)getpid());
    return path;
}

static int make_file(const char *path, long bytes)
{
    int fd = check(open(path, O_RDWR | O_CREAT | O_TRUNC, 0600), path);
    for (long done = 0; done < bytes; done += BLOCK)
        if (write(fd, block, BLOCK) != BLOCK)
            fail(path);
    return fd;
}

static void opens(long times)
{
    const char *path = file_path("open");
    close(make_file(path, 0));
    start();
    while (times--)
        close(check(open(path, O_RDONLY), path));
    stop();
    unlink(path);
}

static void stats(long times)
{
    const char *path = file_path("stat");
    struct stat status;
    close(make_file(path, 0));
    start();
    while (times--)
        check(stat(path, &status), path);
    stop();
    unlink(path);
}

static void creates(long times)
{
    const char *path = file_path("create");
    while (times--) {
        close(make_file(path, 0));
        check(unlink(path), path);
    }
}

static void file_reads(long times)
{
    const char *path = file_path("read");
    int fd = make_file(path, FILE_BYTES);
    start();
    for (long i = 0; i < times; i++)
        if (pread(fd, block, BLOCK, i * BLOCK % FILE_BYTES) != BLOCK)
            fail(path);
    stop();
    close(fd);
    unlink(path);
}

static void file_writes(long times)
{
    const char *path = file_path("write");
    int fd = make_file(path, FILE_BYTES);
    start();
    for (long i = 0; i < times; i++)
        if (pwrite(fd, block, BLOCK, i * BLOCK % FILE_BYTES) != BLOCK)
            fail(path);
    stop();
    close(fd);
    unlink(path);
}

/* New data that is on the disk in the end. */
static void synced_writes(long times)
{
    const char *path = file_path("sync");
    while (times--) {
        int fd = make_file(path, FILE_BYTES);
        check(fsync(fd), path);
        close(fd);
        unlink(path);
    }
}

static const struct benchmark benchmarks[] = {
    { "compute", compute, 0, false },
    { "getppid", call_getppid, 0, false },
    { "clock_gettime", call_clock, 0, false },
    { "read-1-byte", read_zero, 0, false },
    { "signal", signals, 0, false },
    { "fork-exit", forks, 0, false },
    { "fork-exec", execs, 0, false },
    { "thread", threads, 0, false },
    { "pipe-round-trip", switches, 0, false },
    { "pipe", pipe_speed, BLOCK, false },
    { "mmap-munmap", maps, 0, false },
    { "page-fault", page_faults, 0, false },
    { "memcpy", copies, BLOCK, false },
    { "malloc-free", mallocs, 0, false },
    { "open-close", opens, 0, true },
    { "stat", stats, 0, true },
    { "create-unlink", creates, 0, true },
    { "file-read", file_reads, BLOCK, true },
    { "file-write", file_writes, BLOCK, true },
};
static const struct benchmark on_disk[] = {
    { "disk-create-unlink", creates, 0, true },
    { "disk-file-read", file_reads, BLOCK, true },
    { "disk-file-write", file_writes, BLOCK, true },
    { "disk-write-fsync", synced_writes, FILE_BYTES, true },
};

static uint64_t time_of(const struct benchmark *benchmark, long times)
{
    start();
    stopped = 0;
    benchmark->run(times);
    if (!stopped)
        stop();
    return stopped - started;
}

static void measure(const struct benchmark *benchmark)
{
    if (only && !strstr(benchmark->name, only))
        return;
    const uint64_t enough = (uint64_t)round_ms * 1000000u;
    long times = 1;
    uint64_t taken;
    while ((taken = time_of(benchmark, times)) < enough)
        times = taken < enough / 16 ? times * 8 : times * 2;
    double best = (double)taken;
    for (int i = 1; i < ROUNDS; i++) {
        double next = (double)time_of(benchmark, times);
        best = next < best ? next : best;
    }
    best /= (double)times;
    if (benchmark->bytes)
        printf("%-20s %12.0f MB/s\n", benchmark->name, (double)benchmark->bytes * 1000 / best);
    else
        printf("%-20s %12.1f ns\n", benchmark->name, best);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    bool quit = false;
    const struct arg_option options[] = {
        ARG_STRING('d', "directory", &directory, "DIR", "where to make files, instead of /tmp"),
        ARG_STRING('D', "disk", &disk, "DIR", "also measure files there, and how fast they are saved"),
        ARG_STRING('o', "only", &only, "TEXT", "only what has TEXT in its name"),
        ARG_NUMBER('t', "time", &round_ms, "MS", "how long each round takes at least"),
        ARG_FLAG(0, "nothing", &quit, "end at once, as what fork-exec starts does"),
        ARG_END
    };
    const struct arg_program program = {
        .name = "bench", .summary = "Measure how fast the system is.", .options = options,
    };
    args_parse(&program, argc, &argv);
    if (quit)
        return 0;
    for (size_t i = 0; i < sizeof(benchmarks) / sizeof(*benchmarks); i++)
        measure(&benchmarks[i]);
    directory = disk;
    for (size_t i = 0; disk && i < sizeof(on_disk) / sizeof(*on_disk); i++)
        measure(&on_disk[i]);
    return 0;
}
