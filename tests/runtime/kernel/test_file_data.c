/*
 * test_file_data.c - file times, and the calls that change or copy file data
 * without a buffer: utimensat, fallocate, copy_file_range and sendfile.
 *
 * Most cases run on the root filesystem (ext4 or FrFS) and on /tmp (ramfs), which
 * store files in very different ways.
 */
#include "test_framework.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#define BLOCK 4096

static const char *const files[] = { "/data_test", "/tmp/data_test" };
#define FILES 2

static unsigned char buf[3 * BLOCK];

/* Volatile, so that the compiler does not warn about the calls that get it. */
static void *volatile bad_pointer = (void *)8;

/* The errno of a call that failed, or 0. */
static int err(long rc)
{
    return rc < 0 ? errno : 0;
}

static int create(const char *path, int blocks, int fill)
{
    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);

    memset(buf, fill, BLOCK);
    for (int i = 0; i < blocks; i++)
        if (write(fd, buf, BLOCK) != BLOCK)
            return -1;
    return fd;
}

/* Whether bytes `from` to `to` of the file are all `value`. */
static int filled(int fd, long from, long to, int value)
{
    while (from < to) {
        long n = to - from < BLOCK ? to - from : BLOCK;

        if (pread(fd, buf, (size_t)n, from) != n)
            return 0;
        for (long i = 0; i < n; i++)
            if (buf[i] != value)
                return 0;
        from += n;
    }
    return 1;
}

static int before(struct timespec a, struct timespec b)
{
    return a.tv_sec != b.tv_sec ? a.tv_sec < b.tv_sec : a.tv_nsec < b.tv_nsec;
}

static int test_set_times(void)
{
    struct timespec ts[2] = { { 1000000000, 123456789 }, { 2000000000, 5 } };
    struct timeval tv[2] = { { 11, 12 }, { 13, 14 } };
    struct utimbuf ut = { 21, 22 };
    struct stat st, now;

    for (int i = 0; i < FILES; i++) {
        int fd = create(files[i], 1, 'a');

        TEST_ASSERT(fd >= 0, "create");
        TEST_ASSERT_EQ(fstat(fd, &now), 0, "fstat");
        TEST_ASSERT(now.st_mtime > 1600000000, "a new file has the real time");
        TEST_ASSERT_EQ(utimensat(AT_FDCWD, files[i], ts, 0), 0, "utimensat");
        TEST_ASSERT_EQ(stat(files[i], &st), 0, "stat");
        TEST_ASSERT(st.st_atim.tv_sec == 1000000000 &&
                    st.st_atim.tv_nsec == 123456789, "atime, to the nanosecond");
        TEST_ASSERT(st.st_mtim.tv_sec == 2000000000 && st.st_mtim.tv_nsec == 5,
                    "mtime");
        TEST_ASSERT(!before(st.st_ctim, now.st_ctim), "the ctime is the present");

        TEST_ASSERT_EQ(utimes(files[i], tv), 0, "utimes");
        TEST_ASSERT_EQ(stat(files[i], &st), 0, "stat");
        TEST_ASSERT(st.st_atime == 11 && st.st_mtim.tv_nsec == 14000, "microseconds");
        TEST_ASSERT_EQ(utime(files[i], &ut), 0, "utime");
        TEST_ASSERT_EQ(stat(files[i], &st), 0, "stat");
        TEST_ASSERT(st.st_atime == 21 && st.st_mtime == 22, "seconds");

        ts[0].tv_nsec = UTIME_OMIT;
        ts[1].tv_nsec = UTIME_NOW;
        TEST_ASSERT_EQ(futimens(fd, ts), 0, "futimens");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT_EQ((long)st.st_atime, 21, "UTIME_OMIT leaves a time alone");
        TEST_ASSERT(!before(st.st_mtim, now.st_mtim), "UTIME_NOW is the present");
        ts[1].tv_nsec = UTIME_OMIT;
        now = st;
        TEST_ASSERT_EQ(futimens(fd, ts), 0, "omit both");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(!before(now.st_ctim, st.st_ctim), "nothing changes");
        ts[0].tv_nsec = 123456789;
        ts[1].tv_nsec = 5;

        TEST_ASSERT_EQ(close(fd), 0, "close");
        TEST_ASSERT_EQ(unlink(files[i]), 0, "unlink");
    }
    return TEST_PASS;
}

static int test_set_times_errors(void)
{
    struct timespec bad[2] = { { 1, 1000000000 }, { 1, 0 } };
    struct timespec ok[2] = { { 1, 0 }, { 2, 0 } };
    struct stat st;
    int fd = create("/data_test", 0, 0), dir;

    TEST_ASSERT(fd >= 0, "create");
    TEST_ASSERT_EQ(err(futimens(fd, bad)), EINVAL, "nanoseconds out of range");
    bad[0] = (struct timespec){ -1, 0 };
    TEST_ASSERT_EQ(err(futimens(fd, bad)), EINVAL, "a time before 1970");
    bad[0] = (struct timespec){ 1L << 50, 0 };
    TEST_ASSERT_EQ(err(futimens(fd, bad)), EINVAL, "one that cannot be stored");
    TEST_ASSERT_EQ(err(futimens(-1, ok)), EBADF, "a bad descriptor");
    TEST_ASSERT_EQ(err(futimens(fd, bad_pointer)), EFAULT, "a bad pointer");
    TEST_ASSERT_EQ(err(utimensat(AT_FDCWD, "/none", ok, 0)), ENOENT, "no file");
    TEST_ASSERT_EQ(err(utimensat(AT_FDCWD, "", ok, 0)), ENOENT, "no name");
    TEST_ASSERT_EQ(err(utimensat(AT_FDCWD, NULL, ok, 0)), EFAULT, "no path");
    TEST_ASSERT_EQ(err(utimensat(AT_FDCWD, "/data_test", ok, 0x8000)), EINVAL,
                   "an unknown flag");

    TEST_ASSERT_EQ(symlink("/data_test", "/data_link"), 0, "symlink");
    TEST_ASSERT_EQ(utimensat(AT_FDCWD, "/data_link", ok, AT_SYMLINK_NOFOLLOW), 0,
                   "the link itself");
    TEST_ASSERT_EQ(lstat("/data_link", &st), 0, "lstat");
    TEST_ASSERT_EQ((long)st.st_mtime, 2, "has the time");
    TEST_ASSERT_EQ(stat("/data_link", &st), 0, "stat");
    TEST_ASSERT(st.st_mtime > 2, "and its target does not");
    dir = open("/", O_RDONLY | O_DIRECTORY);
    TEST_ASSERT_EQ(utimensat(dir, "data_link", ok, 0), 0, "relative, through it");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_mtime, 2, "the target has the time");

    close(dir);
    close(fd);
    TEST_ASSERT_EQ(unlink("/data_link"), 0, "unlink");
    TEST_ASSERT_EQ(unlink("/data_test"), 0, "unlink");
    return TEST_PASS;
}

/* Which of the three times each operation changes. */
static int test_times_follow_use(void)
{
    static const char *const dirs[] = { "/data_dir", "/tmp/data_dir" };
    static const char *const names[] = { "/data_dir/f", "/tmp/data_dir/f" };
    static const char *const others[] = { "/data_dir/g", "/tmp/data_dir/g" };
    const struct timespec old[2] = { { 100, 0 }, { 200, 0 } };
    const struct timespec read_since[2] = { { 300, 0 }, { 200, 0 } };
    struct stat st;

    for (int i = 0; i < FILES; i++) {
        struct timespec ctime;
        int fd;

        TEST_ASSERT_EQ(mkdir(dirs[i], 0755), 0, "mkdir");
        TEST_ASSERT_EQ(utimensat(AT_FDCWD, dirs[i], old, 0), 0, "utimensat");
        fd = create(names[i], 1, 'a');
        TEST_ASSERT(fd >= 0, "create");
        TEST_ASSERT_EQ(stat(dirs[i], &st), 0, "stat");
        TEST_ASSERT(st.st_mtime > 200, "a new name changes the directory");

        TEST_ASSERT_EQ(futimens(fd, old), 0, "futimens");
        TEST_ASSERT_EQ(pread(fd, buf, 1, 0), 1, "read");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(st.st_atime > 200, "the first read since a write counts");
        TEST_ASSERT_EQ((long)st.st_mtime, 200, "and is not a modification");
        ctime = st.st_ctim;

        TEST_ASSERT_EQ(pwrite(fd, "x", 1, 0), 1, "write");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(st.st_mtime > 200 && !before(st.st_ctim, ctime),
                    "a write changes mtime and ctime");

        TEST_ASSERT_EQ(futimens(fd, read_since), 0, "futimens");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        ctime = st.st_ctim;
        usleep(20000);
        TEST_ASSERT_EQ(chmod(names[i], 0600), 0, "chmod");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(before(ctime, st.st_ctim), "chmod changes the ctime");
        ctime = st.st_ctim;
        usleep(20000);
        TEST_ASSERT_EQ(link(names[i], others[i]), 0, "link");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(before(ctime, st.st_ctim), "so does link");
        ctime = st.st_ctim;
        usleep(20000);
        TEST_ASSERT_EQ(unlink(others[i]), 0, "unlink");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT(before(ctime, st.st_ctim), "and unlink");
        TEST_ASSERT_EQ((long)st.st_mtime, 200, "none of them is a modification");

        close(fd);
        TEST_ASSERT_EQ(unlink(names[i]), 0, "unlink");
        TEST_ASSERT_EQ(rmdir(dirs[i]), 0, "rmdir");
    }
    return TEST_PASS;
}

static int test_fallocate_modes(void)
{
    struct stat st;

    for (int i = 0; i < FILES; i++) {
        int fd = create(files[i], 2, 'a');

        TEST_ASSERT(fd >= 0, "create");
        TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_KEEP_SIZE, 0, 4 * BLOCK), 0, "keep");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT_EQ((long)st.st_size, 2 * BLOCK, "the size stays");
        TEST_ASSERT(filled(fd, 0, 2 * BLOCK, 'a'), "and so does the data");
        TEST_ASSERT_EQ(fallocate(fd, 0, BLOCK, 3 * BLOCK + 100), 0, "extend");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT_EQ((long)st.st_size, 4 * BLOCK + 100, "the file is longer");
        TEST_ASSERT(filled(fd, 0, 2 * BLOCK, 'a'), "the data is the same");
        TEST_ASSERT(filled(fd, 2 * BLOCK, 4 * BLOCK + 100, 0), "the rest is zero");

        TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_ZERO_RANGE, 10, 20), 0, "zero");
        TEST_ASSERT(filled(fd, 0, 10, 'a') && filled(fd, 10, 30, 0) &&
                    filled(fd, 30, BLOCK, 'a'), "exactly the range");
        TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                                 BLOCK - 50, BLOCK + 50), 0, "punch a hole");
        TEST_ASSERT(filled(fd, 30, BLOCK - 50, 'a') &&
                    filled(fd, BLOCK - 50, 2 * BLOCK, 0), "it reads as zero");
        TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
        TEST_ASSERT_EQ((long)st.st_size, 4 * BLOCK + 100, "the size stays");
        TEST_ASSERT_EQ(pwrite(fd, "b", 1, BLOCK + 5), 1, "write into the hole");
        TEST_ASSERT(filled(fd, BLOCK, BLOCK + 5, 0) &&
                    filled(fd, BLOCK + 5, BLOCK + 6, 'b') &&
                    filled(fd, BLOCK + 6, 2 * BLOCK, 0), "only that is there");
        close(fd);
        TEST_ASSERT_EQ(unlink(files[i]), 0, "unlink");
    }
    return TEST_PASS;
}

/* st_blocks on the disk, where blocks come and go one at a time. */
static int test_fallocate_storage(void)
{
    struct stat st;
    int fd = create("/data_test", 0, 0);
    long extra;                 /* FrFS has a block that says where the others are */

    TEST_ASSERT(fd >= 0, "create");
    TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_KEEP_SIZE, 0, 14 * BLOCK), 0, "reserve");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    extra = (long)st.st_blocks - 14 * 8;
    TEST_ASSERT(extra == 0 || extra == 8, "14 blocks");
    TEST_ASSERT_EQ((long)st.st_size, 0, "of an empty file");
    TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                             11 * BLOCK, 2 * BLOCK), 0, "punch on both sides");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_blocks, 12 * 8 + extra, "two blocks are free again");
    TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                             BLOCK + 1, BLOCK), 0, "parts of two blocks");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_blocks, 12 * 8 + extra, "free none");
    TEST_ASSERT_EQ(ftruncate(fd, 0), 0, "truncate to the size it has");
    TEST_ASSERT_EQ(posix_fallocate(fd, 0, 1), 0, "posix_fallocate");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_size, 1, "makes the file longer");
    close(fd);
    TEST_ASSERT_EQ(unlink("/data_test"), 0, "unlink");

    /* This one stays, for the check of the volume that follows the tests: storage
     * past the end and holes are both valid there. */
    fd = create("/data_reserved", 1, 'r');
    TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_KEEP_SIZE, 0, 14 * BLOCK), 0, "reserve");
    TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                             2 * BLOCK, 11 * BLOCK), 0, "punch");
    close(fd);
    return TEST_PASS;
}

static int test_fallocate_errors(void)
{
    int p[2], fd, rd;

    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    for (int i = 0; i < FILES; i++) {
        fd = create(files[i], 1, 'a');
        rd = open(files[i], O_RDONLY);
        TEST_ASSERT(fd >= 0 && rd >= 0, "create");
        TEST_ASSERT_EQ(err(fallocate(fd, 0, -1, 1)), EINVAL, "offset");
        TEST_ASSERT_EQ(err(fallocate(fd, 0, 0, 0)), EINVAL, "length");
        TEST_ASSERT_EQ(err(fallocate(fd, 0, INT64_MAX, 1)), EFBIG, "overflow");
        TEST_ASSERT_EQ(err(fallocate(fd, 0, 1L << 50, 1)), EFBIG, "too large");
        TEST_ASSERT_EQ(err(pwrite(fd, "x", 1, 1L << 50)), EFBIG, "or a write");
        TEST_ASSERT_EQ(err(fallocate(fd, 0x40, 0, 1)), EOPNOTSUPP, "mode");
        TEST_ASSERT_EQ(err(fallocate(fd, FALLOC_FL_PUNCH_HOLE, 0, 1)), EOPNOTSUPP,
                       "a hole that changes the size");
        TEST_ASSERT_EQ(err(fallocate(rd, 0, 0, 1)), EBADF, "a read-only fd");
        TEST_ASSERT_EQ(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                                 1L << 50, 1), 0, "a hole past the end is there");
        TEST_ASSERT(filled(fd, 0, BLOCK, 'a'), "nothing changed");
        close(fd);
        close(rd);
        TEST_ASSERT_EQ(unlink(files[i]), 0, "unlink");
    }
    TEST_ASSERT_EQ(err(fallocate(p[1], 0, 0, 1)), ESPIPE, "a pipe");
    TEST_ASSERT_EQ(posix_fallocate(-1, 0, 1), EBADF, "the error is the result");
    close(p[0]);
    close(p[1]);
    return TEST_PASS;
}

static int test_copy_range(void)
{
    off_t from = 100, to = 50;
    int a = create("/data_test", 3, 'a');
    int b = create("/tmp/data_test", 0, 0);

    TEST_ASSERT(a >= 0 && b >= 0, "create");
    TEST_ASSERT_EQ(lseek(a, 7, SEEK_SET), 7, "seek");
    TEST_ASSERT_EQ(copy_file_range(a, &from, b, &to, 2 * BLOCK, 0), 2 * BLOCK,
                   "copy to another filesystem");
    TEST_ASSERT(from == 100 + 2 * BLOCK && to == 50 + 2 * BLOCK, "both move on");
    TEST_ASSERT(lseek(a, 0, SEEK_CUR) == 7 && lseek(b, 0, SEEK_CUR) == 0,
                "the descriptors do not");
    TEST_ASSERT(filled(b, 0, 50, 0) && filled(b, 50, 50 + 2 * BLOCK, 'a'), "data");
    TEST_ASSERT_EQ(copy_file_range(a, NULL, b, NULL, 1 << 20, 0), 3 * BLOCK - 7,
                   "up to the end, from the positions");
    TEST_ASSERT(lseek(a, 0, SEEK_CUR) == 3 * BLOCK &&
                lseek(b, 0, SEEK_CUR) == 3 * BLOCK - 7, "which move");
    TEST_ASSERT_EQ(copy_file_range(a, NULL, b, NULL, 10, 0), 0, "nothing is left");

    from = 0;
    to = BLOCK;
    TEST_ASSERT_EQ(copy_file_range(a, &from, a, &to, BLOCK, 0), BLOCK,
                   "within one file");
    from = 0;
    to = BLOCK - 1;
    TEST_ASSERT_EQ(err(copy_file_range(a, &from, a, &to, BLOCK, 0)), EINVAL,
                   "but not over itself");
    TEST_ASSERT_EQ(err(copy_file_range(a, NULL, b, NULL, 1, 1)), EINVAL, "flags");
    from = -1;
    TEST_ASSERT_EQ(err(copy_file_range(a, &from, b, NULL, 1, 0)), EINVAL, "offset");
    TEST_ASSERT_EQ(err(copy_file_range(a, bad_pointer, b, NULL, 1, 0)), EFAULT,
                   "a bad pointer");
    TEST_ASSERT_EQ(err(copy_file_range(a, NULL, -1, NULL, 1, 0)), EBADF, "no fd");
    close(b);
    b = open("/tmp/data_test", O_RDONLY);
    TEST_ASSERT_EQ(err(copy_file_range(a, NULL, b, NULL, 1, 0)), EBADF,
                   "a read-only target");
    close(b);
    b = open("/tmp/data_test", O_WRONLY | O_APPEND);
    TEST_ASSERT_EQ(err(copy_file_range(a, NULL, b, NULL, 1, 0)), EBADF,
                   "a target that only appends");
    TEST_ASSERT_EQ(fcntl(b, F_SETFL, 0), 0, "stop appending");
    TEST_ASSERT_EQ(pwrite(b, "z", 1, 0), 1, "write");
    TEST_ASSERT_EQ(fcntl(b, F_GETFL) & O_APPEND, 0, "F_SETFL has changed it");
    close(a);
    close(b);
    TEST_ASSERT_EQ(unlink("/data_test"), 0, "unlink");
    TEST_ASSERT_EQ(unlink("/tmp/data_test"), 0, "unlink");
    return TEST_PASS;
}

static int test_sendfile(void)
{
    enum { TOTAL = 40 * BLOCK };    /* more than a pipe holds */
    int fd = create("/tmp/data_test", 40, 's');
    long got = 0, n;
    off_t from = 5;
    int p[2], status, wrong = 0;
    pid_t pid;

    TEST_ASSERT(fd >= 0, "create");
    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    TEST_ASSERT_EQ(sendfile(p[1], fd, &from, 10), 10, "send to a pipe");
    TEST_ASSERT_EQ((long)from, 15, "the offset moves");
    TEST_ASSERT_EQ((long)lseek(fd, 0, SEEK_CUR), TOTAL, "the position does not");
    TEST_ASSERT_EQ(read(p[0], buf, sizeof(buf)), 10, "read");

    /* A reader that takes its time makes the copy wait for room. */
    lseek(fd, 0, SEEK_SET);
    pid = fork();
    if (pid == 0) {
        close(p[0]);
        _exit(sendfile(p[1], fd, NULL, TOTAL) != TOTAL);
    }
    TEST_ASSERT(pid > 0, "fork");
    close(p[1]);
    usleep(50000);
    while ((n = read(p[0], buf, sizeof(buf))) > 0) {
        for (long i = 0; i < n; i++)
            wrong += buf[i] != 's';
        got += n;
    }
    TEST_ASSERT_EQ(got, TOTAL, "everything arrives");
    TEST_ASSERT_EQ(wrong, 0, "unchanged");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "wait");
    TEST_ASSERT_EQ(status, 0, "and was counted");
    close(p[0]);

    /* A pipe that is full takes part of it; the rest has not been read. */
    TEST_ASSERT_EQ(pipe2(p, O_NONBLOCK), 0, "pipe2");
    lseek(fd, 0, SEEK_SET);
    n = sendfile(p[1], fd, NULL, TOTAL);
    TEST_ASSERT(n > 0 && n < TOTAL, "a short count");
    TEST_ASSERT_EQ((long)lseek(fd, 0, SEEK_CUR), n, "is where the file is");
    TEST_ASSERT_EQ(err(sendfile(p[1], fd, NULL, 1)), EAGAIN, "then EAGAIN");
    TEST_ASSERT_EQ((long)lseek(fd, 0, SEEK_CUR), n, "without moving");
    TEST_ASSERT_EQ(err(sendfile(fd, p[0], NULL, 1)), EINVAL, "only from a file");
    TEST_ASSERT_EQ(err(sendfile(p[0], fd, NULL, 1)), EBADF, "only to a writer");
    close(p[0]);
    close(p[1]);
    close(fd);
    TEST_ASSERT_EQ(unlink("/tmp/data_test"), 0, "unlink");
    return TEST_PASS;
}

/* Far apart, and after each other in any order. */
static int test_sparse(void)
{
    static const long at[] = { 5L << 30, 0, 1L << 20, (1L << 40) + 77, 3 };
    const int count = sizeof(at) / sizeof(at[0]);
    int fd = open("/tmp/data_sparse", O_CREAT | O_TRUNC | O_RDWR, 0644);
    struct stat st;

    for (int i = 0; i < count; i++)
        TEST_ASSERT_EQ(pwrite(fd, &"abcde"[i], 1, at[i]), 1, "write");
    for (int i = 0; i < count; i++) {
        char c[2];

        TEST_ASSERT(pread(fd, c, 2, at[i]) >= 1 && c[0] == "abcde"[i], "read");
    }
    TEST_ASSERT(filled(fd, 1L << 30, (1L << 30) + BLOCK, 0), "a hole");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_size, at[3] + 1, "size");
    TEST_ASSERT_EQ((long)st.st_blocks, 4 * 8, "only what was written has memory");
    TEST_ASSERT_EQ(ftruncate(fd, 2), 0, "truncate");
    TEST_ASSERT_EQ(ftruncate(fd, 6L << 30), 0, "and longer");
    TEST_ASSERT(filled(fd, 2, BLOCK, 0) && filled(fd, 5L << 30, (5L << 30) + 8, 0),
                "the old bytes are gone");
    TEST_ASSERT_EQ(fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.st_blocks, 8, "and their memory");
    close(fd);
    TEST_ASSERT_EQ(unlink("/tmp/data_sparse"), 0, "unlink");
    return TEST_PASS;
}

/* More than one allocation could hold. */
static int test_large(void)
{
    const int mib = 20;
    static unsigned char block[1 << 16];
    int fd = open("/tmp/data_large", O_CREAT | O_TRUNC | O_RDWR, 0644);

    for (int i = 0; i < mib * 16; i++) {
        memset(block, i, sizeof(block));
        TEST_ASSERT_EQ(write(fd, block, sizeof(block)), (long)sizeof(block), "write");
    }
    for (int i = 0; i < mib * 16; i += 7)
        TEST_ASSERT(filled(fd, (long)i << 16, ((long)i << 16) + BLOCK, i & 255), "read");
    close(fd);
    TEST_ASSERT_EQ(unlink("/tmp/data_large"), 0, "unlink");
    return TEST_PASS;
}

/* Remove the files of a large directory while it is being read. */
static int test_large_directory(void)
{
    enum { COUNT = 300 };
    static unsigned char seen[COUNT];
    struct dirent *e;
    char name[40];
    DIR *dir;

    memset(seen, 0, sizeof(seen));
    TEST_ASSERT_EQ(mkdir("/tmp/many", 0755), 0, "mkdir");
    for (int i = 0; i < COUNT; i++) {
        int fd;

        snprintf(name, sizeof(name), "/tmp/many/%d", i);
        fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0644);
        TEST_ASSERT(fd >= 0, "create");
        close(fd);
    }
    TEST_ASSERT_EQ(err(rmdir("/tmp/many")), ENOTEMPTY, "rmdir");
    dir = opendir("/tmp/many");
    TEST_ASSERT(dir != NULL, "opendir");
    while ((e = readdir(dir))) {
        int i = 0;

        if (e->d_name[0] == '.')
            continue;
        for (const char *c = e->d_name; *c; c++)
            i = i * 10 + (*c - '0');
        TEST_ASSERT(i < COUNT && !seen[i], "each one once");
        seen[i] = 1;
        snprintf(name, sizeof(name), "/tmp/many/%d", i);
        TEST_ASSERT_EQ(unlink(name), 0, "unlink");
    }
    closedir(dir);
    for (int i = 0; i < COUNT; i++)
        TEST_ASSERT(seen[i], "all of them");
    TEST_ASSERT_EQ(rmdir("/tmp/many"), 0, "rmdir");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "data_set_times", test_set_times, false },
    { "data_set_times_errors", test_set_times_errors, false },
    { "data_times_follow_use", test_times_follow_use, false },
    { "data_fallocate_modes", test_fallocate_modes, false },
    { "data_fallocate_storage", test_fallocate_storage, false },
    { "data_fallocate_errors", test_fallocate_errors, false },
    { "data_copy_range", test_copy_range, false },
    { "data_sendfile", test_sendfile, false },
    { "data_sparse", test_sparse, false },
    { "data_large", test_large, false },
    { "data_large_directory", test_large_directory, false },
};

struct test_suite test_file_data = {
    .name = "File Times and Copies",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
