/*
 * test_rootfs.c - the writable root filesystem, end to end. It can be ext4 or FrFS, so
 * these cases check what both of them do. With FS_BUS=9p it is a directory of the host,
 * and what the host's filesystem does differently can fail, such as rootfs_maximum_size.
 *
 * Each case works under its own directory and removes it, which itself asserts
 * that nothing was left behind (rmdir refuses a non-empty directory). `make
 * test-runtime` then runs tools/fsck_image.py on the image, so a leaked block or
 * a wrong link count fails the run even when every case here passes.
 */
#include "test_framework.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

#define BLOCK      4096
#define TOO_FAR    (1L << 50)          /* more than any filesystem here can store */
#define DIR        "/rootfs_test"
#define TYPE(mode) ((mode) & 0170000)

static long call(long n, long a, long b, long c)
{
    register long fourth asm("r10") = 0;    /* wait4() would store something there */
    long ret;

    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(fourth)
                 : "rcx", "r11", "memory");
    return ret;
}

#define sc_open(p, f)      call(SYS_open, (long)(p), (f), 0644)
#define sc_close(fd)       call(SYS_close, (fd), 0, 0)
#define sc_read(fd, b, n)  call(SYS_read, (fd), (long)(b), (n))
#define sc_write(fd, b, n) call(SYS_write, (fd), (long)(b), (n))
#define sc_seek(fd, off)   call(SYS_lseek, (fd), (off), 0)
#define sc_mkdir(p)        call(SYS_mkdir, (long)(p), 0755, 0)
#define sc_rmdir(p)        call(SYS_rmdir, (long)(p), 0, 0)
#define sc_unlink(p)       call(SYS_unlink, (long)(p), 0, 0)
#define sc_rename(a, b)    call(SYS_rename, (long)(a), (long)(b), 0)
#define sc_link(a, b)      call(SYS_link, (long)(a), (long)(b), 0)
#define sc_symlink(a, b)   call(SYS_symlink, (long)(a), (long)(b), 0)
#define sc_truncate(p, n)  call(SYS_truncate, (long)(p), (n), 0)
#define sc_stat(p, st)     call(SYS_stat, (long)(p), (long)(st), 0)
#define sc_fstat(fd, st)   call(SYS_fstat, (fd), (long)(st), 0)
#define sc_chdir(p)        call(SYS_chdir, (long)(p), 0, 0)

static unsigned char buf[BLOCK];

/* Create `path` holding `text`. Returns 0 or the failing call's result. */
static long put_file(const char *path, const char *text)
{
    long fd = sc_open(path, O_CREAT | O_TRUNC | O_WRONLY);
    long n;

    if (fd < 0)
        return fd;
    n = sc_write(fd, text, strlen(text));
    sc_close(fd);
    return n == (long)strlen(text) ? 0 : n < 0 ? n : -EIO;
}

/* Whether `path` holds exactly `text`. */
static int holds(const char *path, const char *text)
{
    long fd = sc_open(path, O_RDONLY);
    long n;

    if (fd < 0)
        return 0;
    n = sc_read(fd, buf, sizeof(buf));
    sc_close(fd);
    return n == (long)strlen(text) && !memcmp(buf, text, (size_t)n);
}

static uint32_t nlink_of(const char *path)
{
    struct kstat st;

    return sc_stat(path, &st) < 0 ? 0 : st.nlink;
}

/* Number of entries getdents reports, "." and ".." included. */
static int count_entries(const char *path)
{
    long fd = sc_open(path, O_RDONLY | O_DIRECTORY);
    int count = 0;
    long n;

    if (fd < 0)
        return (int)fd;
    while ((n = call(SYS_getdents, fd, (long)buf, sizeof(buf))) > 0)
        for (long off = 0; off < n;
             off += ((struct kdirent *)(buf + off))->d_reclen)
            count++;
    sc_close(fd);
    return n < 0 ? (int)n : count;
}

/* Some filesystems of a host, such as btrfs, give every directory one link. */
static bool counts_directory_links(void)
{
    return nlink_of("/") > 1;
}

static int test_directories(void)
{
    uint32_t root_links = nlink_of("/");
    struct kstat st, up;

    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    TEST_ASSERT_EQ(sc_mkdir(DIR), -EEXIST, "mkdir of an existing name");
    TEST_ASSERT_EQ(sc_mkdir(DIR "/a/"), 0, "mkdir accepts a trailing slash");
    TEST_ASSERT_EQ(sc_mkdir(DIR "/x/y"), -ENOENT, "mkdir without a parent");
    TEST_ASSERT_EQ(count_entries(DIR), 3, "'.', '..' and the subdirectory");
    if (counts_directory_links()) {
        TEST_ASSERT_EQ((int)nlink_of(DIR), 3, "a subdirectory links its parent");
        TEST_ASSERT_EQ((int)nlink_of("/"), (int)root_links + 1, "so does DIR");
    }
    TEST_ASSERT_EQ(sc_stat(DIR "/a/..", &up), 0, "stat through ..");
    TEST_ASSERT_EQ(sc_stat(DIR, &st), 0, "stat");
    TEST_ASSERT_EQ((long)st.ino, (long)up.ino, ".. is the parent");

    TEST_ASSERT_EQ(sc_rmdir(DIR), -ENOTEMPTY, "rmdir of a non-empty directory");
    TEST_ASSERT_EQ(sc_rmdir(DIR "/a/."), -EINVAL, "rmdir of .");
    TEST_ASSERT_EQ(sc_unlink(DIR "/a"), -EISDIR, "unlink of a directory");
    TEST_ASSERT(sc_open(DIR "/a", O_WRONLY) == -EISDIR, "open for writing");
    TEST_ASSERT_EQ(sc_rmdir("/tmp"), -EBUSY, "rmdir of a mountpoint");
    TEST_ASSERT_EQ(sc_rmdir(DIR "/a"), 0, "rmdir");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    TEST_ASSERT_EQ((int)nlink_of("/"), (int)root_links, "the link is dropped");
    return TEST_PASS;
}

/* Enough long names for several directory blocks, then reuse of the space. */
static int test_many_entries(void)
{
    enum { FILES = 150 };
    struct kstat full, again;
    char path[128];
    int bad = 0;

    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < FILES; i++) {
            snprintf(path, sizeof(path),
                     DIR "/a_name_long_enough_to_fill_directory_blocks_%d", i);
            bad += put_file(path, path) != 0;
        }
        TEST_ASSERT_EQ(bad, 0, "every create should succeed");
        TEST_ASSERT_EQ(count_entries(DIR), FILES + 2, "every name is listed");
        TEST_ASSERT_EQ(sc_stat(DIR, round ? &again : &full), 0, "stat");
        /* Remove in an order that leaves holes on both sides of entries. */
        for (int i = 0; i < FILES; i++) {
            snprintf(path, sizeof(path),
                     DIR "/a_name_long_enough_to_fill_directory_blocks_%d",
                     i * 7 % FILES);
            bad += !holds(path, path);
            bad += sc_unlink(path) != 0;
        }
        TEST_ASSERT_EQ(bad, 0, "every file reads back and unlinks");
        TEST_ASSERT_EQ(count_entries(DIR), 2, "the directory is empty again");
    }
    TEST_ASSERT(full.size > BLOCK, "the names took more than one block");
    TEST_ASSERT_EQ((long)again.size, (long)full.size, "freed space is reused");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    return TEST_PASS;
}

/* 14 blocks: 12 direct ones and two behind the indirect block. */
static int test_large_file(void)
{
    const char *path = "/rootfs_large";
    struct kstat st;
    int bad = 0;
    long fd = sc_open(path, O_CREAT | O_RDWR);

    TEST_ASSERT(fd >= 0, "create");
    for (int i = 0; i < 14; i++) {
        memset(buf, 'a' + i, sizeof(buf));
        bad += sc_write(fd, buf, sizeof(buf)) != BLOCK;
    }
    TEST_ASSERT_EQ(bad, 0, "every write is complete");
    sc_seek(fd, 0);
    for (int i = 0; i < 14; i++) {
        bad += sc_read(fd, buf, sizeof(buf)) != BLOCK;
        bad += buf[0] != 'a' + i || buf[BLOCK - 1] != 'a' + i;
    }
    TEST_ASSERT_EQ(bad, 0, "every block reads back");
    TEST_ASSERT_EQ(sc_fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.size, 14 * BLOCK, "size");
    TEST_ASSERT(st.blocks >= 14 * 8 && st.blocks <= 15 * 8,
                "storage of 14 blocks, and maybe one that says where they are");

    TEST_ASSERT_EQ(sc_truncate(path, 100), 0, "shrink");
    TEST_ASSERT_EQ(sc_fstat(fd, &st), 0, "fstat");
    TEST_ASSERT_EQ((long)st.size, 100, "an open descriptor sees the new size");
    TEST_ASSERT_EQ((long)st.blocks, 8, "the other blocks are released");
    TEST_ASSERT_EQ(sc_truncate(path, 13 * BLOCK), 0, "grow");
    TEST_ASSERT_EQ(sc_seek(fd, 0), 0, "seek");
    TEST_ASSERT_EQ(sc_read(fd, buf, sizeof(buf)), BLOCK, "read");
    TEST_ASSERT(buf[99] == 'a' && buf[100] == 0 && buf[BLOCK - 1] == 0,
                "old bytes do not come back after growing");

    /* One byte far into the file leaves holes. This is the last one that FrFS can store. */
    TEST_ASSERT_EQ(sc_seek(fd, 1036L * BLOCK - 1), 1036L * BLOCK - 1, "seek");
    TEST_ASSERT_EQ(sc_write(fd, "z", 1), 1, "write the last byte");
    TEST_ASSERT_EQ(sc_seek(fd, 500L * BLOCK), 500L * BLOCK, "seek to a hole");
    TEST_ASSERT_EQ(sc_read(fd, buf, sizeof(buf)), BLOCK, "read a hole");
    TEST_ASSERT(buf[0] == 0 && buf[BLOCK - 1] == 0, "a hole is zeroes");
    sc_close(fd);
    TEST_ASSERT_EQ(sc_unlink(path), 0, "unlink");
    return TEST_PASS;
}

static int test_maximum_size(void)
{
    const char *path = "/rootfs_far";
    long fd = sc_open(path, O_CREAT | O_RDWR), wrote, cut;

    TEST_ASSERT(fd >= 0, "create");
    TEST_ASSERT_EQ(sc_seek(fd, TOO_FAR), TOO_FAR, "seek past the maximum");
    wrote = sc_write(fd, "z", 1);
    cut = sc_truncate(path, TOO_FAR);
    sc_close(fd);
    TEST_ASSERT_EQ(sc_unlink(path), 0, "unlink");
    TEST_ASSERT_EQ(wrote, -EFBIG, "write there");
    TEST_ASSERT_EQ(cut, -EFBIG, "or truncate");
    return TEST_PASS;
}

static int test_unlink_while_open(void)
{
    struct kstat old, new;
    long fd;

    TEST_ASSERT_EQ(put_file("/rootfs_open", "old"), 0, "create");
    fd = sc_open("/rootfs_open", O_RDWR);
    TEST_ASSERT(fd >= 0, "open");
    TEST_ASSERT_EQ(sc_unlink("/rootfs_open"), 0, "unlink");
    TEST_ASSERT_EQ(sc_open("/rootfs_open", O_RDONLY), -ENOENT, "the name is gone");
    /* A new file must not be given the blocks or the inode still in use. */
    TEST_ASSERT_EQ(put_file("/rootfs_open", "new"), 0, "create the name again");
    TEST_ASSERT_EQ(sc_fstat(fd, &old), 0, "fstat");
    TEST_ASSERT_EQ(sc_stat("/rootfs_open", &new), 0, "stat");
    TEST_ASSERT(old.ino != new.ino, "they are different files");
    TEST_ASSERT_EQ((int)old.nlink, 0, "the open one has no names");
    TEST_ASSERT_EQ(sc_read(fd, buf, sizeof(buf)), 3, "read the open one");
    TEST_ASSERT_EQ(memcmp(buf, "old", 3), 0, "its data is intact");
    TEST_ASSERT_EQ(sc_write(fd, "er", 2), 2, "and it can still be written");
    sc_close(fd);
    TEST_ASSERT(holds("/rootfs_open", "new"), "the new file is unaffected");
    TEST_ASSERT_EQ(sc_unlink("/rootfs_open"), 0, "unlink");
    return TEST_PASS;
}

static int test_rename(void)
{
    bool counted = counts_directory_links();
    char cwd[64];
    long fd;

    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    TEST_ASSERT_EQ(sc_mkdir(DIR "/a"), 0, "mkdir");
    TEST_ASSERT_EQ(sc_mkdir(DIR "/b"), 0, "mkdir");
    TEST_ASSERT_EQ(put_file(DIR "/a/f", "one"), 0, "create");
    TEST_ASSERT_EQ(put_file(DIR "/b/g", "two"), 0, "create");

    /* Replace a file in another directory, with the source open. */
    fd = sc_open(DIR "/a/f", O_WRONLY);
    TEST_ASSERT_EQ(sc_rename(DIR "/a/f", DIR "/b/g"), 0, "rename over a file");
    TEST_ASSERT(holds(DIR "/b/g", "one"), "the target is the source");
    TEST_ASSERT_EQ(sc_open(DIR "/a/f", O_RDONLY), -ENOENT, "the source is gone");
    TEST_ASSERT_EQ(sc_write(fd, "ONE", 3), 3, "write through the old descriptor");
    sc_close(fd);
    TEST_ASSERT(holds(DIR "/b/g", "ONE"), "both see one inode");

    TEST_ASSERT_EQ(sc_rename(DIR "/b/g", DIR "/a"), -EISDIR, "file over dir");
    TEST_ASSERT_EQ(sc_rename(DIR "/a", DIR "/b/g"), -ENOTDIR, "dir over file");
    TEST_ASSERT_EQ(sc_rename(DIR "/a", DIR "/b"), -ENOTEMPTY, "over a full dir");
    TEST_ASSERT_EQ(sc_rename(DIR, DIR "/a/x"), -EINVAL, "dir into itself");
    TEST_ASSERT_EQ(sc_rename(DIR "/b/g", "/tmp/g"), -EXDEV, "across filesystems");
    TEST_ASSERT_EQ(sc_rename("/tmp", "/tmp2"), -EBUSY, "a mountpoint");
    TEST_ASSERT_EQ(sc_rename(DIR "/b/g", DIR "/b/g"), 0, "onto itself");
    TEST_ASSERT(holds(DIR "/b/g", "ONE"), "which changes nothing");

    /* Move a directory that is the working directory. */
    TEST_ASSERT_EQ(sc_chdir(DIR "/b"), 0, "chdir");
    TEST_ASSERT_EQ(sc_rename(DIR "/b", DIR "/a/c"), 0, "move a directory");
    TEST_ASSERT_EQ(call(SYS_getcwd, (long)cwd, sizeof(cwd), 0), 0, "getcwd");
    TEST_ASSERT_EQ(strcmp(cwd, DIR "/a/c"), 0, "the cwd moved with it");
    TEST_ASSERT(holds("../c/g", "ONE"), ".. is the new parent");
    if (counted) {
        TEST_ASSERT_EQ((int)nlink_of(DIR), 3, "the old parent lost a link");
        TEST_ASSERT_EQ((int)nlink_of(DIR "/a"), 3, "the new parent gained one");
    }
    TEST_ASSERT_EQ(sc_chdir("/"), 0, "chdir");

    TEST_ASSERT_EQ(sc_mkdir(DIR "/d"), 0, "mkdir");
    TEST_ASSERT_EQ(sc_rename(DIR "/a/c", DIR "/d"), 0, "over an empty dir");
    if (counted)
        TEST_ASSERT_EQ((int)nlink_of(DIR), 4, "it replaced a subdirectory");
    TEST_ASSERT_EQ(sc_unlink(DIR "/d/g"), 0, "unlink");
    TEST_ASSERT_EQ(sc_rmdir(DIR "/d"), 0, "rmdir");
    TEST_ASSERT_EQ(sc_rmdir(DIR "/a"), 0, "rmdir");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    return TEST_PASS;
}

static int test_links(void)
{
    struct kstat st;

    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    TEST_ASSERT_EQ(put_file(DIR "/f", "data"), 0, "create");
    TEST_ASSERT_EQ(sc_link(DIR "/f", DIR "/hard"), 0, "link");
    TEST_ASSERT_EQ((int)nlink_of(DIR "/f"), 2, "two names");
    TEST_ASSERT_EQ(sc_link(DIR, DIR "/dir"), -EPERM, "link to a directory");
    TEST_ASSERT_EQ(sc_link(DIR "/f", "/tmp/f"), -EXDEV, "across filesystems");
    TEST_ASSERT_EQ(sc_unlink(DIR "/f"), 0, "unlink the first name");
    TEST_ASSERT(holds(DIR "/hard", "data"), "the second still works");
    TEST_ASSERT_EQ((int)nlink_of(DIR "/hard"), 1, "one name");

    TEST_ASSERT_EQ(sc_symlink("hard", DIR "/soft"), 0, "relative symlink");
    TEST_ASSERT(holds(DIR "/soft", "data"), "resolves beside the link");
    TEST_ASSERT_EQ(sc_symlink(DIR, DIR "/up"), 0, "absolute symlink");
    TEST_ASSERT(holds(DIR "/up/up/soft", "data"), "links inside a path");
    TEST_ASSERT_EQ(call(SYS_lstat, (long)DIR "/soft", (long)&st, 0), 0, "lstat");
    TEST_ASSERT_EQ((int)TYPE(st.mode), 0120000, "is a symlink");
    TEST_ASSERT_EQ(sc_symlink("loop", DIR "/loop"), 0, "a link to itself");
    TEST_ASSERT_EQ(sc_stat(DIR "/loop", &st), -ELOOP, "is ELOOP");

    TEST_ASSERT_EQ(sc_unlink(DIR "/loop"), 0, "unlink");
    TEST_ASSERT_EQ(sc_unlink(DIR "/up"), 0, "unlink removes the link itself");
    TEST_ASSERT_EQ(sc_unlink(DIR "/soft"), 0, "unlink");
    TEST_ASSERT_EQ(sc_unlink(DIR "/hard"), 0, "unlink");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    return TEST_PASS;
}

static int test_append_and_attributes(void)
{
    struct kstat st;
    long fd, rd, chown;

    TEST_ASSERT_EQ(put_file("/rootfs_log", "one"), 0, "create");
    fd = sc_open("/rootfs_log", O_WRONLY | O_APPEND);
    TEST_ASSERT_EQ(sc_write(fd, "two", 3), 3, "append");
    TEST_ASSERT_EQ(sc_seek(fd, 0), 0, "seek");
    TEST_ASSERT_EQ(sc_write(fd, "three", 5), 5, "append ignores the offset");
    sc_close(fd);
    TEST_ASSERT(holds("/rootfs_log", "onetwothree"), "in order");

    rd = sc_open("/rootfs_log", O_RDONLY);
    TEST_ASSERT_EQ(call(SYS_ftruncate, rd, 0, 0), -EINVAL, "needs a writable fd");
    TEST_ASSERT_EQ(call(SYS_chmod, (long)"/rootfs_log", 0600, 0), 0, "chmod");
    chown = call(SYS_chown, (long)"/rootfs_log", 7, 8);
    TEST_ASSERT(chown == 0 || chown == -EPERM, "chown, which the host may not allow");
    TEST_ASSERT_EQ(sc_fstat(rd, &st), 0, "fstat");
    TEST_ASSERT_EQ((int)st.mode, 0100600, "mode");
    TEST_ASSERT(chown < 0 || (st.uid == 7 && st.gid == 8), "owner");
    TEST_ASSERT(st.mtime_sec > 1600000000, "a real modification time");
    sc_close(rd);
    TEST_ASSERT_EQ(sc_unlink("/rootfs_log"), 0, "unlink");
    return TEST_PASS;
}

static int test_path_edges(void)
{
    struct kstat root, up;
    char cwd[64];

    TEST_ASSERT_EQ(sc_stat("/", &root), 0, "stat /");
    TEST_ASSERT_EQ(sc_stat("/../..", &up), 0, "the root is its own parent");
    TEST_ASSERT_EQ((long)up.ino, (long)root.ino, "so .. stays there");
    TEST_ASSERT_EQ(sc_stat("/tmp/../bin/hello", &up), 0, ".. leaves a mount");
    TEST_ASSERT_EQ(sc_stat("/bin/hello/x", &up), -ENOTDIR, "through a file");
    TEST_ASSERT_EQ(sc_open("/rootfs_none/", O_CREAT | O_WRONLY), -EISDIR,
                   "a file name cannot end in a slash");

    /* A removed working directory stays usable but takes no new entries. */
    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    TEST_ASSERT_EQ(sc_chdir(DIR), 0, "chdir");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    TEST_ASSERT_EQ(put_file("f", "x"), -ENOENT, "create in it");
    TEST_ASSERT_EQ(sc_chdir(".."), 0, "leave it");
    TEST_ASSERT_EQ(call(SYS_getcwd, (long)cwd, sizeof(cwd), 0), 0, "getcwd");
    TEST_ASSERT_EQ(strcmp(cwd, "/"), 0, "back at the root");
    return TEST_PASS;
}

static int test_sync(void)
{
    long fd, tmp;
    int p[2];

    TEST_ASSERT_EQ(put_file("/rootfs_sync", "x"), 0, "create");
    fd = sc_open("/rootfs_sync", O_RDONLY);
    TEST_ASSERT_EQ(fsync((int)fd), 0, "fsync, even through a read-only fd");
    TEST_ASSERT_EQ(fdatasync((int)fd), 0, "fdatasync");
    sc_close(fd);
    TEST_ASSERT_EQ(call(SYS_fsync, fd, 0, 0), -EBADF, "a closed descriptor");
    fd = sc_open("/", O_RDONLY | O_DIRECTORY);
    TEST_ASSERT_EQ(call(SYS_fsync, fd, 0, 0), 0, "a directory");
    sc_close(fd);
    tmp = sc_open("/tmp/rootfs_sync", O_CREAT | O_WRONLY);
    TEST_ASSERT_EQ(call(SYS_fsync, tmp, 0, 0), 0, "a ramfs file");
    sc_close(tmp);
    TEST_ASSERT_EQ(sc_unlink("/tmp/rootfs_sync"), 0, "unlink");
    TEST_ASSERT_EQ(pipe(p), 0, "pipe");
    TEST_ASSERT_EQ(call(SYS_fsync, p[1], 0, 0), -EINVAL, "a pipe has no storage");
    close(p[0]);
    close(p[1]);
    TEST_ASSERT_EQ(call(SYS_sync, 0, 0, 0), 0, "sync");
    TEST_ASSERT_EQ(sc_unlink("/rootfs_sync"), 0, "unlink");
    return TEST_PASS;
}

/* Processes changing one directory at once must not lose or mix up entries. */
static int test_concurrent_writers(void)
{
    enum { WORKERS = 4, ROUNDS = 12 };
    long pids[WORKERS];
    int status, bad = 0;

    TEST_ASSERT_EQ(sc_mkdir(DIR), 0, "mkdir");
    for (int w = 0; w < WORKERS; w++) {
        pids[w] = call(SYS_fork, 0, 0, 0);
        if (pids[w] == 0) {
            char path[64], moved[64];
            int fails = 0;

            for (int i = 0; i < ROUNDS; i++) {
                snprintf(path, sizeof(path), DIR "/w%d_%d", w, i);
                snprintf(moved, sizeof(moved), DIR "/m%d_%d", w, i);
                fails += put_file(path, path) != 0;
                call(SYS_sched_yield, 0, 0, 0);
                fails += sc_rename(path, moved) != 0;
                fails += !holds(moved, path);
                if (i % 2)
                    fails += sc_unlink(moved) != 0;
            }
            call(SYS_exit, fails != 0, 0, 0);
        }
        bad += pids[w] < 0;
    }
    for (int w = 0; w < WORKERS; w++) {
        status = -1;
        call(SYS_wait4, pids[w], (long)&status, 0);
        bad += status != 0;
    }
    TEST_ASSERT_EQ(bad, 0, "every worker succeeds");
    TEST_ASSERT_EQ(count_entries(DIR), 2 + WORKERS * ROUNDS / 2,
                   "exactly the kept files remain");
    for (int w = 0; w < WORKERS; w++) {
        for (int i = 0; i < ROUNDS; i += 2) {
            char path[64], text[64];

            snprintf(path, sizeof(path), DIR "/m%d_%d", w, i);
            snprintf(text, sizeof(text), DIR "/w%d_%d", w, i);
            bad += !holds(path, text);
            bad += sc_unlink(path) != 0;
        }
    }
    TEST_ASSERT_EQ(bad, 0, "with their own contents");
    TEST_ASSERT_EQ(sc_rmdir(DIR), 0, "rmdir");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "rootfs_directories", test_directories, false },
    { "rootfs_many_entries", test_many_entries, false },
    { "rootfs_large_file", test_large_file, false },
    { "rootfs_maximum_size", test_maximum_size, false },
    { "rootfs_unlink_while_open", test_unlink_while_open, false },
    { "rootfs_rename", test_rename, false },
    { "rootfs_links", test_links, false },
    { "rootfs_append_and_attributes", test_append_and_attributes, false },
    { "rootfs_path_edges", test_path_edges, false },
    { "rootfs_sync", test_sync, false },
    { "rootfs_concurrent_writers", test_concurrent_writers, false },
};

struct test_suite test_rootfs = {
    .name = "Root Filesystem",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
