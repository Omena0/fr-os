/*
 * test_procfs.c - /proc: what the files say, and that it is true.
 */
#include "test_framework.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char text[16384];
static char own_name[16];

/* Read a file to `text`, in pieces of `step` bytes. Returns the length, or -errno. */
static long slurp_by(const char *path, size_t step)
{
    int fd = open(path, O_RDONLY);
    size_t len = 0;
    ssize_t n = 0;

    if (fd < 0)
        return -errno;
    while (len + step < sizeof(text) && (n = read(fd, text + len, step)) > 0)
        len += (size_t)n;
    if (n < 0)
        len = (size_t)-errno;
    close(fd);
    if ((long)len >= 0)
        text[len] = '\0';
    return (long)len;
}

static long slurp(const char *path)
{
    return slurp_by(path, 4096);
}

/* Whether a line of a file has `part`, for files that do not fit in `text`. */
static int file_has(const char *path, const char *part)
{
    FILE *f = fopen(path, "r");
    char line[256];
    int found = 0;

    while (f && !found && fgets(line, sizeof(line), f))
        found = strstr(line, part) != NULL;
    if (f)
        fclose(f);
    return found;
}

/* The number behind `name` in `text`, or -1. */
static long long number(const char *name)
{
    const char *at = strstr(text, name);

    return at ? strtoll(at + strlen(name), NULL, 10) : -1;
}

static int has(const char *part)
{
    return strstr(text, part) != NULL;
}

static int contains_name(const char *dir, const char *name)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;

    while (d && (e = readdir(d)))
        found += !strcmp(e->d_name, name);
    if (d)
        closedir(d);
    return found;
}

/* A time such as 12.34, in hundredths of a second. */
static long hundredths(const char *s)
{
    char *end;
    long seconds = strtol(s, &end, 10);

    return *end == '.' ? seconds * 100 + strtol(end + 1, NULL, 10) : -1;
}

static int test_proc_system(void)
{
    long up, idle, later;
    long long total;

    TEST_ASSERT(slurp("/proc/version") > 0 && !strncmp(text, "Fr Core version ", 16),
                "version");
    TEST_ASSERT(slurp("/proc/uptime") > 0, "uptime");
    up = hundredths(text);
    idle = hundredths(strchr(text, ' ') + 1);
    TEST_ASSERT(up > 0 && idle >= 0, "two times");
    usleep(50000);
    TEST_ASSERT(slurp("/proc/uptime") > 0, "uptime again");
    later = hundredths(text);
    TEST_ASSERT(later >= up + 4 && later < up + 3000, "time goes on");

    TEST_ASSERT(slurp("/proc/meminfo") > 0, "meminfo");
    total = number("MemTotal:");
    TEST_ASSERT(total > 1024 && number("MemFree:") > 0 && number("MemFree:") < total,
                "some of the memory is free");
    TEST_ASSERT(number("MemAvailable:") >= number("MemFree:") &&
                number("MemAvailable:") <= total, "what is available");
    TEST_ASSERT(slurp("/proc/cpuinfo") > 0 && has("vendor_id\t: ") && has(" sse2 "),
                "cpuinfo");
    TEST_ASSERT(slurp("/proc/stat") > 0 && !strncmp(text, "cpu  ", 5) &&
                number("btime ") > 1600000000 && number("procs_running ") >= 1, "stat");
    TEST_ASSERT(slurp("/proc/filesystems") > 0 && has("\text4\n") && has("nodev\tproc\n"),
                "filesystems");
    TEST_ASSERT(slurp("/proc/cmdline") > 0, "cmdline");
    return TEST_PASS;
}

static int test_proc_mounts(void)
{
    struct mntent *m;
    int proc = 0, root = 0, mine = 0;
    FILE *f;

    TEST_ASSERT(mkdir("/tmp/proc a\\b", 0755) == 0, "a name with a blank");
    TEST_ASSERT(mount("my source", "/tmp/proc a\\b", "ramfs", MS_RDONLY | MS_NODEV, "") == 0,
                "mount there");
    TEST_ASSERT(slurp("/proc/mounts") > 0 && has("my\\040source /tmp/proc\\040a\\134b ramfs "),
                "blanks are numbers");
    f = setmntent("/proc/self/mounts", "r");
    TEST_ASSERT(f != NULL, "the same for a process");
    while ((m = getmntent(f))) {
        root += !strcmp(m->mnt_dir, "/");
        proc += !strcmp(m->mnt_dir, "/proc") && !strcmp(m->mnt_type, "proc");
        if (!strcmp(m->mnt_dir, "/tmp/proc a\\b"))
            mine += !strcmp(m->mnt_fsname, "my source") && hasmntopt(m, "ro") &&
                    hasmntopt(m, "nodev") && !hasmntopt(m, "no");
    }
    endmntent(f);
    TEST_ASSERT(root == 1 && proc == 1 && mine == 1, "getmntent");
    TEST_ASSERT(umount("/tmp/proc a\\b") == 0 && rmdir("/tmp/proc a\\b") == 0, "unmount");
    TEST_ASSERT(slurp("/proc/mounts") > 0 && !has("source"), "it is gone");
    return TEST_PASS;
}

static int test_proc_self(void)
{
    char path[64], link[256] = "";
    int value = 0;

    prctl(PR_GET_NAME, own_name);
    snprintf(path, sizeof(path), "%d", getpid());
    TEST_ASSERT(readlink("/proc/self", link, sizeof(link)) == (ssize_t)strlen(path) &&
                !strcmp(link, path), "self");
    TEST_ASSERT(contains_name("/proc", path), "the process is listed");

    TEST_ASSERT(prctl(PR_SET_NAME, "a (b) c") == 0 && slurp("/proc/self/comm") == 8 &&
                has("a (b) c\n"), "comm");
    TEST_ASSERT(slurp("/proc/self/stat") > 0 && atoi(text) == getpid() &&
                has(" (a (b) c) R "), "stat");
    prctl(PR_SET_NAME, own_name);
    TEST_ASSERT(slurp("/proc/self/status") > 0 && number("Pid:\t") == getpid() &&
                number("PPid:\t") == getppid() && number("Threads:\t") == 1 &&
                number("VmRSS:\t") > 0 && number("VmSize:\t") > number("VmRSS:\t"),
                "status");

    TEST_ASSERT(slurp("/proc/self/maps") > 0 && has("[stack]\n") && has(" r-xp "), "maps");
    snprintf(path, sizeof(path), "%lx", (unsigned long)&value >> 24);
    TEST_ASSERT(has(path), "with the stack where it is");
    TEST_ASSERT(slurp("/proc/self/cmdline") > 0 && text[0], "cmdline");

    TEST_ASSERT(mkdir("/tmp/proc_cwd", 0755) == 0 && chdir("/tmp/proc_cwd") == 0, "go away");
    memset(link, 0, sizeof(link));
    TEST_ASSERT(readlink("/proc/self/cwd", link, sizeof(link)) > 0 &&
                !strcmp(link, "/tmp/proc_cwd"), "cwd");
    TEST_ASSERT(rmdir("/tmp/proc_cwd") == 0, "remove it");
    memset(link, 0, sizeof(link));
    TEST_ASSERT(readlink("/proc/self/cwd", link, sizeof(link)) > 0 &&
                !strcmp(link, "/tmp/proc_cwd (deleted)"), "it says so");
    TEST_ASSERT(chdir("/") == 0, "go back");
    return TEST_PASS;
}

/* Reading in small pieces gives the same text, and the start makes it anew. */
static int test_proc_reading(void)
{
    static char whole[sizeof(text)];
    char digit[2];
    int fd;

    prctl(PR_GET_NAME, own_name);
    TEST_ASSERT(slurp("/proc/cpuinfo") > 0, "at once");
    strcpy(whole, text);
    TEST_ASSERT(slurp_by("/proc/cpuinfo", 7) == (long)strlen(whole) && !strcmp(text, whole),
                "in pieces");
    fd = open("/proc/self/comm", O_RDONLY);
    TEST_ASSERT(prctl(PR_SET_NAME, "1") == 0 && read(fd, digit, 1) == 1 && digit[0] == '1',
                "read a name");
    TEST_ASSERT(prctl(PR_SET_NAME, "2") == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
                read(fd, digit, 1) == 1 && digit[0] == '2', "and the new one");
    prctl(PR_SET_NAME, own_name);
    close(fd);

    TEST_ASSERT(open("/proc/version", O_WRONLY) < 0 && errno == EACCES, "not for writing");
    TEST_ASSERT(open("/proc/new", O_CREAT | O_WRONLY, 0644) < 0 && errno == EACCES,
                "nothing can be added");
    TEST_ASSERT(unlink("/proc/version") < 0 && errno == EACCES, "or removed");
    return TEST_PASS;
}

static int test_proc_fd(void)
{
    char path[64], link[256] = "";
    struct stat a, b;
    int fd = open("/tmp/proc_file", O_CREAT | O_RDWR, 0644), pipes[2], other;

    TEST_ASSERT(fd >= 0 && write(fd, "kept", 4) == 4, "a file");
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    TEST_ASSERT(readlink(path, link, sizeof(link)) > 0 && !strcmp(link, "/tmp/proc_file"),
                "its path");
    TEST_ASSERT(contains_name("/proc/self/fd", strrchr(path, '/') + 1), "it is listed");
    TEST_ASSERT(unlink("/tmp/proc_file") == 0, "remove it");
    memset(link, 0, sizeof(link));
    TEST_ASSERT(readlink(path, link, sizeof(link)) > 0 &&
                !strcmp(link, "/tmp/proc_file (deleted)"), "it is gone");
    other = open(path, O_RDONLY);
    TEST_ASSERT(other >= 0 && read(other, link, 4) == 4 && !memcmp(link, "kept", 4),
                "but can be opened here");
    TEST_ASSERT(stat(path, &a) == 0 && fstat(fd, &b) == 0 && a.st_ino == b.st_ino &&
                a.st_dev == b.st_dev, "the same file");
    close(other);
    close(fd);
    TEST_ASSERT(readlink(path, link, sizeof(link)) < 0 && errno == ENOENT, "closed");

    TEST_ASSERT(pipe(pipes) == 0, "a pipe");
    snprintf(path, sizeof(path), "/proc/self/fd/%d", pipes[0]);
    memset(link, 0, sizeof(link));
    TEST_ASSERT(readlink(path, link, sizeof(link)) > 0 && !strncmp(link, "pipe:[", 6),
                "has no path");
    snprintf(path, sizeof(path), "/proc/self/fd/%d", pipes[1]);
    TEST_ASSERT(readlink(path, text, sizeof(text)) > 0 && !memcmp(text, link, strlen(link)),
                "and two ends");
    TEST_ASSERT(fstat(pipes[0], &a) == 0 && S_ISFIFO(a.st_mode) &&
                fstat(pipes[1], &b) == 0 && a.st_ino == b.st_ino, "which fstat knows");
    close(pipes[0]);
    close(pipes[1]);
    return TEST_PASS;
}

/* Another process: while it runs, when it has ended, and when nobody knows it any more. */
static int test_proc_other(void)
{
    char dir[32], path[64];
    int status, held, file;
    pid_t pid = fork();

    if (pid == 0) {
        for (;;)
            pause();
    }
    TEST_ASSERT(pid > 0, "fork");
    usleep(30000);
    snprintf(dir, sizeof(dir), "/proc/%d", pid);
    snprintf(path, sizeof(path), "%s/status", dir);
    TEST_ASSERT(slurp(path) > 0 && number("PPid:\t") == getpid() && has("S (sleeping)"),
                "it sleeps");
    file = open(path, O_RDONLY);
    held = open(dir, O_RDONLY | O_DIRECTORY);
    TEST_ASSERT(file >= 0 && held >= 0, "hold on to it");
    kill(pid, SIGKILL);
    usleep(30000);
    TEST_ASSERT(slurp(path) > 0 && has("Z (zombie)") && !has("VmSize"), "it has ended");
    snprintf(path, sizeof(path), "%s/maps", dir);
    TEST_ASSERT_EQ(slurp(path), 0, "without any memory");
    snprintf(path, sizeof(path), "%s/fd/0", dir);
    TEST_ASSERT(open(path, O_RDONLY) < 0 && errno == ENOENT, "or files");
    TEST_ASSERT(waitpid(pid, &status, 0) == pid, "wait for it");
    TEST_ASSERT(open(dir, O_RDONLY) < 0 && errno == ENOENT, "nobody knows it");
    TEST_ASSERT(read(file, path, 1) < 0 && errno == ESRCH, "nor does an open file");
    TEST_ASSERT(openat(held, "status", O_RDONLY) < 0 && errno == ENOENT,
                "nor its directory");
    close(file);
    close(held);
    return TEST_PASS;
}

static volatile int stop;

static void *wait_for_stop(void *arg)
{
    *(volatile int *)arg = gettid();
    while (!stop)
        usleep(1000);
    return NULL;
}

static int test_proc_threads(void)
{
    char name[16], path[64];
    volatile int tid = 0;
    pthread_t thread;

    stop = 0;
    TEST_ASSERT(pthread_create(&thread, NULL, wait_for_stop, (void *)&tid) == 0, "a thread");
    while (!tid)
        usleep(1000);
    snprintf(name, sizeof(name), "%d", tid);
    TEST_ASSERT(slurp("/proc/self/status") > 0 && number("Threads:\t") == 2, "two threads");
    TEST_ASSERT(contains_name("/proc/self/task", name) && !contains_name("/proc", name),
                "it is in its process");
    snprintf(path, sizeof(path), "/proc/self/task/%d/status", tid);
    TEST_ASSERT(slurp(path) > 0 && number("\nPid:\t") == tid && number("Tgid:\t") == getpid(),
                "status");
    snprintf(path, sizeof(path), "/proc/self/task/%d/task", tid);
    TEST_ASSERT(access(path, F_OK) < 0 && errno == ENOENT, "without threads of its own");
    TEST_ASSERT(access("/proc/self/task/1", F_OK) < 0 || getpid() == 1,
                "another process is not one of them");
    stop = 1;
    pthread_join(thread, NULL);
    snprintf(path, sizeof(path), "/proc/self/task/%d", tid);
    TEST_ASSERT(access(path, F_OK) < 0 && errno == ENOENT, "it has ended");
    return TEST_PASS;
}

/* Names of the functions of the kernel, and where a process waits. */
static int test_proc_symbols(void)
{
    char path[32], c;
    int fds[2], status;
    pid_t pid;

    TEST_ASSERT(file_has("/proc/kallsyms", " t module_load\n"), "a function");
    TEST_ASSERT(!file_has("/proc/kallsyms", " no_such_function"), "and not any");
    TEST_ASSERT(slurp("/proc/self/stack") > 0 && has("syscall_dispatch+0x"), "a running process");
    TEST_ASSERT(pipe(fds) == 0, "pipe");
    pid = fork();
    if (pid == 0) {
        close(fds[1]);
        read(fds[0], &c, 1);
        _exit(0);
    }
    usleep(30000);
    snprintf(path, sizeof(path), "/proc/%d/stack", pid);
    TEST_ASSERT(slurp(path) > 0 && has("[<0>] ") && has("pipe_read+0x") &&
                has("syscall_dispatch+0x"), "a process that reads a pipe");
    close(fds[0]);
    close(fds[1]);
    TEST_ASSERT(waitpid(pid, &status, 0) == pid && WIFEXITED(status), "it ends");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "proc_system", test_proc_system, false },
    { "proc_mounts", test_proc_mounts, false },
    { "proc_self", test_proc_self, false },
    { "proc_reading", test_proc_reading, false },
    { "proc_fd", test_proc_fd, false },
    { "proc_other", test_proc_other, false },
    { "proc_threads", test_proc_threads, false },
    { "proc_symbols", test_proc_symbols, false },
};

struct test_suite test_procfs = {
    .name = "Process Filesystem",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
