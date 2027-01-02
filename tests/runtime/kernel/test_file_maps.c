/*
 * test_file_maps.c - files and shared memory in the memory of a process: mmap(2) of a
 * file, msync(2), and how they get along with read, write, truncate and fork.
 *
 * Most cases run on the root filesystem (ext4 or FrFS) and on /tmp (ramfs).
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <uapi/syscall.h>
#include <unistd.h>

#define PAGE 4096

static const char *const files[] = { "/map_test", "/tmp/map_test" };
#define FILES 2

static char buf[PAGE];

static long futex(int *word, int op, int value)
{
    register long no_timeout asm("r10") = 0;
    long ret;

    asm volatile("syscall" : "=a"(ret) : "a"(SYS_futex), "D"(word), "S"(op), "d"(value),
                                         "r"(no_timeout)
                 : "rcx", "r11", "memory");
    return ret;
}

/* A file of `pages` pages, the first full of 'a', the next of 'b' and so on. */
static int create(const char *path, int pages)
{
    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);

    for (int i = 0; i < pages; i++) {
        memset(buf, 'a' + i, PAGE);
        if (write(fd, buf, PAGE) != PAGE)
            return -1;
    }
    return fd;
}

static volatile char *map(int fd, int pages, int prot, int flags)
{
    void *p = mmap(NULL, (size_t)pages * PAGE, prot, flags, fd, 0);

    return p == MAP_FAILED ? NULL : p;
}

static int char_at(int fd, long off)
{
    char c = 0;

    return pread(fd, &c, 1, off) == 1 ? c : -1;
}

/* Where to begin in files[]. If the root is a directory of the host, its files cannot be
 * changed through a mapping. */
static int first(void)
{
    static int found = -1;

    if (found < 0) {
        int fd = create(files[0], 1);
        void *p = (void *)map(fd, 1, PROT_READ | PROT_WRITE, MAP_SHARED);

        found = !p && errno == EINVAL;
        if (p)
            munmap(p, PAGE);
        close(fd);
        unlink(files[0]);
    }
    return found;
}

/* The signal that ends a process which reads `p`, or writes to it. 0 if it lives. */
static int signal_of(volatile char *p, bool write)
{
    int status = 0;
    pid_t pid = fork();

    if (pid == 0) {
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        if (write)
            *p = 1;
        else
            (void)*p;
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

static int test_map_private(void)
{
    for (int i = 0; i < FILES; i++) {
        int fd = create(files[i], 3);
        volatile char *p = map(fd, 3, PROT_READ | PROT_WRITE, MAP_PRIVATE), *q;

        TEST_ASSERT(fd >= 0 && p, "mmap");
        close(fd);              /* the mapping keeps the file */
        TEST_ASSERT(p[0] == 'a' && p[PAGE] == 'b' && p[3 * PAGE - 1] == 'c', "contents");
        p[PAGE + 5] = 'X';
        TEST_ASSERT(p[PAGE + 5] == 'X' && p[PAGE + 4] == 'b', "a copy of the page");
        fd = open(files[i], O_RDONLY);
        TEST_ASSERT_EQ(char_at(fd, PAGE + 5), 'b', "the file has not changed");
        q = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE, fd, 2 * PAGE);
        TEST_ASSERT(q != MAP_FAILED && q[7] == 'c', "mmap with an offset");
        close(fd);
        TEST_ASSERT_EQ(munmap((void *)q, PAGE), 0, "munmap");
        TEST_ASSERT_EQ(munmap((void *)p, 3 * PAGE), 0, "munmap");
        unlink(files[i]);
    }
    return TEST_PASS;
}

static int test_map_shared(void)
{
    for (int i = first(); i < FILES; i++) {
        int fd = create(files[i], 2), fd2;
        volatile char *p = map(fd, 2, PROT_READ | PROT_WRITE, MAP_SHARED);
        volatile char *q = map(fd, 2, PROT_READ, MAP_SHARED);

        TEST_ASSERT(fd >= 0 && p && q, "mmap");
        p[10] = 'X';
        TEST_ASSERT_EQ(q[10], 'X', "the other mapping sees it");
        TEST_ASSERT_EQ(char_at(fd, 10), 'X', "and so does read");
        TEST_ASSERT_EQ(pwrite(fd, "Y", 1, PAGE + 1), 1, "pwrite");
        TEST_ASSERT(p[PAGE + 1] == 'Y' && q[PAGE + 1] == 'Y', "write shows in mappings");

        /* Written back, and changed again. */
        for (int k = 0; k < 3; k++) {
            TEST_ASSERT_EQ(msync((void *)p, 2 * PAGE, MS_SYNC), 0, "msync");
            p[20 + k] = (char)('0' + k);
            TEST_ASSERT_EQ(char_at(fd, 20 + k), '0' + k, "a change after msync");
        }
        TEST_ASSERT_EQ(fsync(fd), 0, "fsync");
        TEST_ASSERT_EQ(munmap((void *)p, 2 * PAGE), 0, "munmap");
        TEST_ASSERT_EQ(munmap((void *)q, 2 * PAGE), 0, "munmap");
        close(fd);
        fd2 = open(files[i], O_RDONLY);
        TEST_ASSERT(char_at(fd2, 10) == 'X' && char_at(fd2, 22) == '2', "it is in the file");
        close(fd2);
        unlink(files[i]);
    }
    return TEST_PASS;
}

static int test_map_shared_fork(void)
{
    for (int i = first(); i <= FILES; i++) {
        int fd = i < FILES ? create(files[i], 1) : -1, status = -1;
        volatile char *p = map(fd, 1, PROT_READ | PROT_WRITE,
                               MAP_SHARED | (fd < 0 ? MAP_ANONYMOUS : 0));
        pid_t pid;

        TEST_ASSERT(p != NULL, "mmap");
        p[0] = 'p';
        pid = fork();
        if (pid == 0) {
            bool ok = p[0] == 'p';

            p[1] = 'c';
            _exit(ok ? 0 : 1);
        }
        TEST_ASSERT(waitpid(pid, &status, 0) == pid && status == 0, "the child reads it");
        TEST_ASSERT_EQ(p[1], 'c', "the parent sees what the child wrote");
        p[2] = 'q';
        TEST_ASSERT_EQ(p[2], 'q', "and can still write");
        if (fd >= 0)
            TEST_ASSERT(char_at(fd, 1) == 'c' && char_at(fd, 2) == 'q', "the file too");
        TEST_ASSERT_EQ(munmap((void *)p, PAGE), 0, "munmap");
        if (fd >= 0) {
            close(fd);
            unlink(files[i]);
        }
    }
    return TEST_PASS;
}

static int test_map_end_of_file(void)
{
    for (int i = first(); i < FILES; i++) {
        int fd = create(files[i], 2);
        volatile char *p, *q;

        TEST_ASSERT_EQ(ftruncate(fd, PAGE + 100), 0, "ftruncate");
        p = map(fd, 4, PROT_READ | PROT_WRITE, MAP_SHARED);
        q = map(fd, 4, PROT_READ | PROT_WRITE, MAP_PRIVATE);
        TEST_ASSERT(p && q, "mmap may be longer than the file");
        TEST_ASSERT(p[PAGE + 99] == 'b' && p[PAGE + 100] == 0, "zeroes behind the end");
        TEST_ASSERT_EQ(signal_of(p + 2 * PAGE, false), SIGBUS, "reading behind the file");
        TEST_ASSERT_EQ(signal_of(p + 2 * PAGE, true), SIGBUS, "writing behind the file");
        TEST_ASSERT_EQ(signal_of(q + 2 * PAGE, true), SIGBUS, "also a private mapping");
        TEST_ASSERT(read(fd, (void *)(p + 2 * PAGE), 1) == -1 && errno == EFAULT,
                    "the kernel gets there no better");

        /* What is written behind the end is not in the file when it grows. */
        p[PAGE + 200] = 'Z';
        TEST_ASSERT_EQ(ftruncate(fd, 3 * PAGE), 0, "grow");
        TEST_ASSERT_EQ(char_at(fd, PAGE + 200), 0, "zeroes in the new part");
        TEST_ASSERT(p[PAGE + 200] == 0 && p[2 * PAGE] == 0, "and in the mapping");
        p[PAGE + 200] = 'N';
        p[2 * PAGE] = 'N';
        TEST_ASSERT(char_at(fd, PAGE + 200) == 'N' && char_at(fd, 2 * PAGE) == 'N',
                    "the new part can be written");

        TEST_ASSERT_EQ(ftruncate(fd, 50), 0, "shrink");
        TEST_ASSERT(p[49] == 'a' && p[50] == 0, "the new last page");
        TEST_ASSERT_EQ(signal_of(p + PAGE, false), SIGBUS, "a page that is gone");
        TEST_ASSERT_EQ(ftruncate(fd, 2 * PAGE), 0, "grow");
        TEST_ASSERT(p[PAGE] == 0 && p[50] == 0, "nothing of it comes back");
        munmap((void *)p, 4 * PAGE);
        munmap((void *)q, 4 * PAGE);
        close(fd);
        unlink(files[i]);
    }
    return TEST_PASS;
}

static int test_map_holes(void)
{
    struct stat st;

    for (int i = first(); i < FILES; i++) {
        int fd = create(files[i], 1);
        volatile char *p;

        TEST_ASSERT_EQ(ftruncate(fd, 50 * PAGE), 0, "ftruncate");
        p = map(fd, 50, PROT_READ | PROT_WRITE, MAP_SHARED);
        TEST_ASSERT(p != NULL, "mmap");
        TEST_ASSERT_EQ(p[30 * PAGE], 0, "a hole has zeroes");
        for (int k = 1; k < 50; k += 7)
            p[k * PAGE + k] = (char)k;
        TEST_ASSERT_EQ(msync((void *)p, 50 * PAGE, MS_SYNC), 0, "msync");
        for (int k = 1; k < 50; k += 7)
            TEST_ASSERT_EQ(char_at(fd, k * PAGE + k), k, "written into a hole");
        TEST_ASSERT(fstat(fd, &st) == 0 && st.st_blocks >= 8 * 8, "it has storage now");
        TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0,
                                 9 * PAGE), 0, "punch");
        TEST_ASSERT(p[0] == 0 && p[8 * PAGE + 8] == 0 && p[15 * PAGE + 15] == 15,
                    "a hole in a mapping");
        p[0] = 'h';
        TEST_ASSERT_EQ(char_at(fd, 0), 'h', "and it can be written again");
        munmap((void *)p, 50 * PAGE);
        close(fd);
        unlink(files[i]);
    }
    return TEST_PASS;
}

static int test_map_permissions(void)
{
    int fd, pipes[2], dir;
    void *p;

    for (int i = first(); i < FILES; i++) {
        close(create(files[i], 1));
        fd = open(files[i], O_RDONLY);
        TEST_ASSERT(!map(fd, 1, PROT_READ | PROT_WRITE, MAP_SHARED) && errno == EACCES,
                    "a shared writable mapping needs O_RDWR");
        p = (void *)map(fd, 1, PROT_READ, MAP_SHARED);
        TEST_ASSERT(p && mprotect(p, PAGE, PROT_READ | PROT_WRITE) == -1 && errno == EACCES,
                    "and mprotect does not get around that");
        munmap(p, PAGE);
        p = (void *)map(fd, 1, PROT_READ, MAP_PRIVATE);
        TEST_ASSERT(p && mprotect(p, PAGE, PROT_READ | PROT_WRITE) == 0, "a private one can");
        *(volatile char *)p = 'x';
        TEST_ASSERT_EQ(char_at(fd, 0), 'a', "without changing the file");
        munmap(p, PAGE);
        close(fd);
        fd = open(files[i], O_WRONLY);
        TEST_ASSERT(!map(fd, 1, PROT_READ, MAP_PRIVATE) && errno == EACCES, "O_WRONLY");
        close(fd);

        fd = open(files[i], O_RDWR);
        p = (void *)map(fd, 1, PROT_READ, MAP_SHARED);
        TEST_ASSERT(p && mprotect(p, PAGE, PROT_READ | PROT_WRITE) == 0, "O_RDWR");
        *(volatile char *)p = 'w';
        TEST_ASSERT_EQ(char_at(fd, 0), 'w', "writing after mprotect");
        munmap(p, PAGE);
        TEST_ASSERT(mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE, fd, 100) == MAP_FAILED &&
                    errno == EINVAL, "an offset that is not a page");
        close(fd);
        unlink(files[i]);
    }
    TEST_ASSERT(!map(-1, 1, PROT_READ, MAP_PRIVATE) && errno == EBADF, "no file");
    TEST_ASSERT_EQ(pipe(pipes), 0, "pipe");
    TEST_ASSERT(!map(pipes[0], 1, PROT_READ, MAP_PRIVATE) && errno == ENODEV, "a pipe");
    close(pipes[0]);
    close(pipes[1]);
    dir = open("/", O_RDONLY | O_DIRECTORY);
    TEST_ASSERT(!map(dir, 1, PROT_READ, MAP_PRIVATE) && errno == ENODEV, "a directory");
    close(dir);
    return TEST_PASS;
}

static int test_map_unlinked(void)
{
    for (int i = first(); i < FILES; i++) {
        int fd = create(files[i], 2);
        volatile char *p = map(fd, 2, PROT_READ | PROT_WRITE, MAP_SHARED);

        TEST_ASSERT(p != NULL, "mmap");
        close(fd);
        TEST_ASSERT_EQ(unlink(files[i]), 0, "unlink");
        TEST_ASSERT_EQ(p[PAGE], 'b', "the file is still there");
        p[PAGE] = 'u';
        TEST_ASSERT_EQ(p[PAGE], 'u', "and can change");
        TEST_ASSERT_EQ(munmap((void *)p, 2 * PAGE), 0, "munmap is the end of it");
    }
    return TEST_PASS;
}

/* Areas of a file are split, moved and joined like others. */
static int test_map_parts(void)
{
    for (int i = first(); i < FILES; i++) {
        int fd = create(files[i], 6);
        char *p = (char *)map(fd, 6, PROT_READ | PROT_WRITE, MAP_SHARED), *q;

        TEST_ASSERT(p != NULL, "mmap");
        TEST_ASSERT_EQ(munmap(p + PAGE, PAGE), 0, "a hole in the mapping");
        TEST_ASSERT(p[2 * PAGE] == 'c' && p[5 * PAGE] == 'f', "the rest is where it was");
        TEST_ASSERT_EQ(mprotect(p + 3 * PAGE, PAGE, PROT_READ), 0, "mprotect");
        TEST_ASSERT(p[3 * PAGE] == 'd' && p[4 * PAGE] == 'e', "a part in the middle");
        TEST_ASSERT_EQ(mprotect(p + 3 * PAGE, PAGE, PROT_READ | PROT_WRITE), 0, "mprotect");
        q = mremap(p + 2 * PAGE, 4 * PAGE, 8 * PAGE, MREMAP_MAYMOVE);
        TEST_ASSERT(q != MAP_FAILED && q[0] == 'c' && q[3 * PAGE] == 'f', "mremap");
        q[PAGE] = 'M';
        TEST_ASSERT_EQ(char_at(fd, 3 * PAGE), 'M', "the right part of the file");
        TEST_ASSERT_EQ(madvise(q, 4 * PAGE, MADV_DONTNEED), 0, "madvise");
        TEST_ASSERT(q[PAGE] == 'M' && q[2 * PAGE] == 'e', "the contents are those of the file");
        munmap(p, PAGE);
        munmap(q, 8 * PAGE);
        close(fd);
        unlink(files[i]);
    }
    return TEST_PASS;
}

static int test_map_copy(void)
{
    static const char text[] = "through the mapping";
    static const char other[] = "/tmp/map_test_2";
    int a = create(files[first()], 2), b = create(other, 2), zero;
    char *p = (char *)map(a, 2, PROT_READ | PROT_WRITE, MAP_SHARED);
    char *q = (char *)map(b, 2, PROT_READ | PROT_WRITE, MAP_SHARED), *z;

    TEST_ASSERT(p && q, "mmap");
    /* The kernel reads and writes the mappings. */
    TEST_ASSERT_EQ(pwrite(b, p + PAGE - 50, 100, 1000), 100, "write from a mapping");
    TEST_ASSERT(q[1049] == 'a' && q[1050] == 'b', "into the other file");
    TEST_ASSERT_EQ(pwrite(a, text, sizeof(text), 0), (long)sizeof(text), "write");
    TEST_ASSERT_EQ(pread(a, q + PAGE - 5, sizeof(text), 0), (long)sizeof(text),
                   "read into a mapping");
    TEST_ASSERT(!memcmp(q + PAGE - 5, text, sizeof(text)), "over the end of a page");
    TEST_ASSERT_EQ(pread(a, p + 100, sizeof(text), 0), (long)sizeof(text),
                   "a file into itself");
    TEST_ASSERT(!memcmp(p + 100, text, sizeof(text)), "contents");

    zero = open("/dev/zero", O_RDWR);
    z = (char *)map(zero, 2, PROT_READ | PROT_WRITE, MAP_PRIVATE);
    TEST_ASSERT(z && z[PAGE] == 0, "/dev/zero");
    z[PAGE] = 1;
    munmap(z, 2 * PAGE);
    z = (char *)map(zero, 1, PROT_READ | PROT_WRITE, MAP_SHARED);
    TEST_ASSERT(z && z[0] == 0, "/dev/zero, shared");
    z[0] = 1;
    munmap(z, PAGE);
    close(zero);
    munmap(p, 2 * PAGE);
    munmap(q, 2 * PAGE);
    close(a);
    close(b);
    unlink(files[first()]);
    unlink(other);
    return TEST_PASS;
}

/* Two processes that wait for each other in shared memory. */
static int test_map_futex(void)
{
    int *word = (int *)map(-1, 1, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS);
    int status = -1;
    pid_t pid;

    TEST_ASSERT(word != NULL, "mmap");
    pid = fork();
    if (pid == 0) {
        while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == 0)
            futex(word, FUTEX_WAIT, 0);
        _exit(7);
    }
    usleep(50000);              /* it waits now */
    __atomic_store_n(word, 1, __ATOMIC_RELEASE);
    TEST_ASSERT_EQ(futex(word, FUTEX_WAKE, 1), 1, "one process is woken");
    TEST_ASSERT(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
                WEXITSTATUS(status) == 7, "and goes on");
    munmap(word, PAGE);
    return TEST_PASS;
}

static int test_msync_errors(void)
{
    char *p = (char *)map(-1, 3, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS);

    TEST_ASSERT(p != NULL, "mmap");
    TEST_ASSERT_EQ(msync(p, 3 * PAGE, MS_SYNC), 0, "nothing to do");
    TEST_ASSERT_EQ(msync(p, 3 * PAGE, MS_ASYNC | MS_INVALIDATE), 0, "MS_ASYNC");
    TEST_ASSERT(msync(p, PAGE, MS_SYNC | MS_ASYNC) == -1 && errno == EINVAL, "both");
    TEST_ASSERT(msync(p + 1, PAGE, MS_SYNC) == -1 && errno == EINVAL, "not a page");
    TEST_ASSERT(msync(p, PAGE, 64) == -1 && errno == EINVAL, "unknown flag");
    munmap(p + PAGE, PAGE);
    TEST_ASSERT(msync(p, 3 * PAGE, MS_SYNC) == -1 && errno == ENOMEM, "a hole");
    munmap(p, 3 * PAGE);
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "map_private", test_map_private, false },
    { "map_shared", test_map_shared, false },
    { "map_shared_fork", test_map_shared_fork, false },
    { "map_end_of_file", test_map_end_of_file, false },
    { "map_holes", test_map_holes, false },
    { "map_permissions", test_map_permissions, false },
    { "map_unlinked", test_map_unlinked, false },
    { "map_parts", test_map_parts, false },
    { "map_copy", test_map_copy, false },
    { "map_futex", test_map_futex, false },
    { "msync_errors", test_msync_errors, false },
};

struct test_suite test_file_maps = {
    .name = "File Mappings",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
