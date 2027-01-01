/*
 * test_file_data.c - file times: utimensat, and what changes them.
 *
 * Most cases run on the root filesystem (FrFS) and on /tmp (ramfs), which store
 * files in very different ways.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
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
    bad[0] = (struct timespec){ 1L << 40, 0 };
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

static struct test_case cases[] = {
    { "data_set_times", test_set_times, false },
    { "data_set_times_errors", test_set_times_errors, false },
    { "data_times_follow_use", test_times_follow_use, false },
};

struct test_suite test_file_data = {
    .name = "File Times",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
