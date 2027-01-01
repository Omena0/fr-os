/*
 * test_file_syscalls.c - File management syscall tests
 *
 * Tests for syscalls 64-91: open, openat, close, read, write, lseek,
 * pread, pwrite, readv, writev, stat, fstat, lstat, access, mkdir, rmdir,
 * unlink, rename, chdir, chmod, chown, ...
 */

#include "test_framework.h"
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <uapi/syscall.h>

/* Syscall numbers from uapi/syscall.h - already defined via <unistd.h> */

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
    register long r10 asm("r10") = a4;
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}


/* O_* flags from uapi/syscall.h */
#define O_RDONLY    0x0
#define O_WRONLY    0x1
#define O_RDWR      0x2
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_NONBLOCK  0x800

/* lseek whence values */
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2

/* errno values */
#define ENOENT      2
#define EEXIST      17
#define EINVAL      22
#define EBADF       9
#define EISDIR      21
#define ENOTDIR     20
#define EPERM       1
#define EACCES      13
#define ENOSPC      28
#define ESPIPE      29
#define ENOTTY      25
#define ENOTEMPTY   39
#define EXDEV       18

/* ===== open / close ===== */

static int test_open_basic(void) {
    /* O_CREAT on the writable /tmp mount creates the file. */
    long ret = syscall3(SYS_open, (long)"/tmp/creat_target", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    TEST_ASSERT(ret >= 0, "O_CREAT in writable /tmp should succeed");
    if (ret >= 0)
        syscall1(SYS_close, ret);
    return TEST_PASS;
}

static int test_open_excl_existing(void) {
    /* O_CREAT|O_EXCL on a non-existent file succeeds; on an existing one it
     * is refused with EEXIST. */
    long first = syscall3(SYS_open, (long)"/tmp/excl_target", O_CREAT | O_EXCL | O_WRONLY, 0644);
    TEST_ASSERT(first >= 0, "O_EXCL|O_CREAT on a fresh name should succeed");
    if (first >= 0)
        syscall1(SYS_close, first);
    long second = syscall3(SYS_open, (long)"/tmp/excl_target", O_CREAT | O_EXCL | O_WRONLY, 0644);
    TEST_ASSERT_EQ(second, -EEXIST, "O_EXCL|O_CREAT on an existing name should return EEXIST");
    return TEST_PASS;
}

static int test_open_nonexistent(void) {
    long ret = syscall3(SYS_open, (long)"/tmp/nonexistent", O_RDONLY, 0);
    TEST_ASSERT_EQ(ret, -ENOENT, "open nonexistent file should fail with ENOENT");
    return TEST_PASS;
}

static int test_open_invalid_flags(void) {
    /* O_RDWR | O_WRONLY is O_ACCMODE itself - the kernel must reject it. */
    long ret = syscall3(SYS_open, (long)"/tmp/badflags", O_RDWR | O_WRONLY, 0);
    TEST_ASSERT_EQ(ret, -EINVAL, "open with conflicting access mode should return EINVAL");
    return TEST_PASS;
}

static int test_close_invalid_fd(void) {
    long ret = syscall1(SYS_close, 999);
    TEST_ASSERT_EQ(ret, -EBADF, "close invalid fd should return EBADF");
    return TEST_PASS;
}

static int test_close_stdin_stdout_stderr(void) {
    /* Closing standard fds should work - they're console devices */
    long ret = syscall1(SYS_close, 0); /* stdin */
    TEST_ASSERT(ret == 0 || ret == -EBADF, "close stdin should succeed or return EBADF");
    
    ret = syscall1(SYS_close, 1); /* stdout */
    TEST_ASSERT(ret == 0 || ret == -EBADF, "close stdout should succeed or return EBADF");
    
    ret = syscall1(SYS_close, 2); /* stderr */
    TEST_ASSERT(ret == 0 || ret == -EBADF, "close stderr should succeed or return EBADF");
    return TEST_PASS;
}

/* ===== write / read ===== */

static int test_write_stdout(void) {
    const char *msg = "hello\n";
    ssize_t ret = syscall3(SYS_write, 1, (long)msg, 6);
    TEST_ASSERT_EQ(ret, 6, "write to stdout should succeed");
    return TEST_PASS;
}

static int test_write_stderr(void) {
    const char *msg = "hello\n";
    ssize_t ret = syscall3(SYS_write, 2, (long)msg, 6);
    TEST_ASSERT_EQ(ret, 6, "write to stderr should succeed");
    return TEST_PASS;
}

static int test_write_invalid_fd(void) {
    const char *msg = "hello";
    long ret = syscall3(SYS_write, 999, (long)msg, 5);
    TEST_ASSERT_EQ(ret, -EBADF, "write to invalid fd should return EBADF");
    return TEST_PASS;
}

static int test_write_zero_length(void) {
    long ret = syscall3(SYS_write, 1, (long)"", 0);
    TEST_ASSERT_EQ(ret, 0, "write zero bytes should return 0");
    return TEST_PASS;
}

static int test_write_null_buffer(void) {
    /* The kernel must reject an unmapped user pointer without crashing.
     * Address 1 is never mapped, so the kernel's user_range_ok() check
     * must catch it before any copy is attempted. (Passing literal NULL
     * to a syscall is undefined behaviour in C, so use an invalid
     * pointer that exercises the same kernel path.) */
    long ret = syscall3(SYS_write, 1, (long)1, 10);
    TEST_ASSERT(ret == -EFAULT || ret == -EBADF,
            "write with unmapped buffer should fail");
    return TEST_PASS;
}

static int test_read_stdin(void) {
    /* read from stdin is blocking - skip in test context */
    return TEST_SKIP;
}

static int test_read_invalid_fd(void) {
    char buf[10];
    long ret = syscall3(SYS_read, 999, (long)buf, 10);
    TEST_ASSERT_EQ(ret, -EBADF, "read from invalid fd should return EBADF");
    return TEST_PASS;
}

static int test_read_zero_length(void) {
    char buf[10];
    long ret = syscall3(SYS_read, 0, (long)buf, 0);
    TEST_ASSERT_EQ(ret, 0, "read zero bytes should return 0");
    return TEST_PASS;
}

static int test_read_null_buffer(void) {
    /* The kernel must reject an unmapped user pointer without crashing.
     * Address 1 is never mapped, so the kernel's user_range_ok() check
     * must catch it before any copy is attempted. (Passing literal NULL
     * to a syscall is undefined behaviour in C, so use an invalid
     * pointer that exercises the same kernel path.) */
    long ret = syscall3(SYS_read, 0, (long)1, 10);
    TEST_ASSERT(ret == -EFAULT || ret == -EBADF,
            "read with unmapped buffer should fail");
    return TEST_PASS;
}

/* ===== lseek ===== */

static int test_lseek_console(void) {
    /* Console (character device) - lseek should return ESPIPE */
    long ret = syscall3(SYS_lseek, 1, 0, SEEK_SET);
    TEST_ASSERT_EQ(ret, -ESPIPE, "lseek on console should return ESPIPE");
    return TEST_PASS;
}

static int test_lseek_invalid_whence(void) {
    long ret = syscall3(SYS_lseek, 1, 0, 999); /* invalid whence */
    TEST_ASSERT_EQ(ret, -EINVAL, "lseek with invalid whence should return EINVAL");
    return TEST_PASS;
}

static int test_lseek_negative_offset(void) {
    /* Seek before start should fail */
    long ret = syscall3(SYS_lseek, 1, -10, SEEK_SET);
    TEST_ASSERT(ret == -EINVAL || ret < 0, "lseek before start should fail");
    return TEST_PASS;
}

/* ===== fstat ===== */

static int test_fstat_stdout(void) {
    struct kstat st;
    long ret = syscall2(SYS_fstat, 1, (long)&st);
    TEST_ASSERT_EQ(ret, 0, "fstat stdout should succeed");
    TEST_ASSERT(st.mode != 0, "fstat should return mode");
    TEST_ASSERT(st.nlink == 1, "fstat should return nlink=1");
    return TEST_PASS;
}

static int test_fstat_invalid_fd(void) {
    struct kstat st;
    long ret = syscall2(SYS_fstat, 999, (long)&st);
    TEST_ASSERT_EQ(ret, -EBADF, "fstat invalid fd should return EBADF");
    return TEST_PASS;
}

/* ===== dup ===== */

static int test_dup_basic(void) {
    /* Dup a standard fd - should return a new valid fd */
    long ret = syscall1(SYS_dup, 1); /* dup stdout */
    TEST_ASSERT(ret >= 3, "dup stdout should return fd >= 3");
    if (ret >= 0) {
        syscall1(SYS_close, ret);
    }
    return TEST_PASS;
}

static int test_fs_open_and_read(void) {
    char buf[4];
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);

    TEST_ASSERT(fd >= 0, "open /bin/hello should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), 4, "read the ELF magic");
    TEST_ASSERT_EQ((unsigned char)buf[0], 0x7f, "the first byte is the ELF magic");
    TEST_ASSERT_EQ(buf[1], 'E', "the second byte is E");
    TEST_ASSERT_EQ(buf[2], 'L', "the third byte is L");
    TEST_ASSERT_EQ(buf[3], 'F', "the fourth byte is F");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_open_cloexec(void) {
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY | O_CLOEXEC, 0);
    long fd_flags, file_flags;

    TEST_ASSERT(fd >= 0, "open with O_CLOEXEC should succeed");
    fd_flags = syscall2(SYS_fcntl, fd, F_GETFD);
    TEST_ASSERT_EQ(fd_flags, FD_CLOEXEC, "O_CLOEXEC should set a descriptor flag");
    file_flags = syscall2(SYS_fcntl, fd, F_GETFL);
    TEST_ASSERT((file_flags & O_CLOEXEC) == 0,
                "O_CLOEXEC must not appear in file status flags");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_lseek(void) {
    struct kstat st;
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);
    long size;

    TEST_ASSERT(fd >= 0, "open /bin/hello should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    size = (long)st.size;
    TEST_ASSERT(size >= 4, "the image should contain an ELF header");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 0, SEEK_END), size,
                   "SEEK_END should return the file size");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, -4, SEEK_CUR), size - 4,
                   "SEEK_CUR should apply a negative offset");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, -1, SEEK_SET), -EINVAL,
                   "SEEK_SET must reject a negative resulting position");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 0, SEEK_SET), 0,
                   "SEEK_SET should rewind the file");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_fstat(void) {
    struct kstat st;
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);

    TEST_ASSERT(fd >= 0, "open /bin/hello should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    TEST_ASSERT(st.size > 4, "the file should have a size");
    TEST_ASSERT_EQ(st.mode & 0170000, 0100000, "the mode should say regular file");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_stat_access(void) {
    struct kstat st;

    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/bin/hello", (long)&st), 0,
                   "stat /bin/hello should succeed");
    TEST_ASSERT(st.size > 4, "stat should report the file size");
    TEST_ASSERT_EQ(st.mode & 0170000, 0100000, "stat should say regular file");
    TEST_ASSERT(st.ino != 0, "stat should report an inode number");

    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", F_OK), 0,
                   "access F_OK on an existing file should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", R_OK), 0,
                   "access R_OK on a readable file should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", W_OK), 0,
                   "access W_OK on a writable mount should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", R_OK | W_OK), 0,
                   "access R_OK|W_OK should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/no/such/file", F_OK),
                   -ENOENT, "access on a missing file should return ENOENT");
    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/no/such/file", (long)&st),
                   -ENOENT, "stat on a missing file should return ENOENT");
    return TEST_PASS;
}

static int test_fs_chdir_getcwd(void) {
    char cwd[256];

    /* getcwd starts at the root. */
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed");
    TEST_ASSERT(cwd[0] == '/', "the initial cwd should be a path from the root");

    /* chdir to /bin (a directory), then getcwd reports it. */
    TEST_ASSERT_EQ(syscall1(SYS_chdir, (long)"/bin"), 0,
                   "chdir /bin should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed after chdir");
    TEST_ASSERT_EQ(strcmp(cwd, "/bin"), 0,
                   "cwd should now be /bin");

    /* chdir to .. returns to /. */
    TEST_ASSERT_EQ(syscall1(SYS_chdir, (long)".."), 0,
                   "chdir .. should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed");
    TEST_ASSERT_EQ(strcmp(cwd, "/"), 0, "cwd should be back at /");

    /* chdir to a regular file must fail with ENOTDIR; the cwd is unchanged. */
    TEST_ASSERT_EQ(syscall1(SYS_chdir, (long)"/bin/hello"), -ENOTDIR,
                   "chdir to a regular file should return ENOTDIR");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed after a failed chdir");
    TEST_ASSERT_EQ(strcmp(cwd, "/"), 0, "the failed chdir must not move the cwd");

    /* A missing directory and a tiny getcwd buffer. */
    TEST_ASSERT_EQ(syscall1(SYS_chdir, (long)"/no/such"), -ENOENT,
                   "chdir to a missing dir should return ENOENT");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, 1), -ERANGE,
                   "getcwd with a too-small buffer should return ERANGE");
    return TEST_PASS;
}

static int test_fs_write_roundtrip(void) {
    /* Creating, writing and re-reading a file on the root filesystem. */
    const char *payload = "writable root";
    char back[32];
    long fd = syscall3(SYS_open, (long)"/rw_probe", O_CREAT | O_WRONLY, 0644);

    TEST_ASSERT(fd >= 0, "open(O_CREAT|O_WRONLY) on the root should succeed");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)payload, 14), 14,
                   "writing to a new root file should succeed");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/rw_probe", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopening the root file for read should succeed");
    if (fd >= 0) {
        memset(back, 0, sizeof(back));
        TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)back, sizeof(back)), 14,
                       "reading back what was written should succeed");
        TEST_ASSERT_EQ(memcmp(back, payload, 14), 0,
                       "the root file holds the bytes written");
        /* A read-only descriptor refuses write(2), with EBADF. */
        char byte = 0;
        TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)&byte, 1), -EBADF,
                       "a read-only descriptor refuses writes");
        syscall1(SYS_close, fd);
    }
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/rw_probe"), 0,
                   "unlinking the probe file should succeed");
    return TEST_PASS;
}

static int test_fs_open_missing(void) {
    TEST_ASSERT_EQ(syscall3(SYS_open, (long)"/no/such/file", O_RDONLY, 0), -ENOENT, "a missing path should return ENOENT");
    return TEST_PASS;
}

static int test_fs_getdents_root(void) {
    char buf[1024];
    long fd = syscall3(SYS_open, (long)"/", O_RDONLY | O_DIRECTORY, 0);
    long n;

    TEST_ASSERT(fd >= 0, "open / should succeed");
    n = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf));
    TEST_ASSERT(n > 0, "getdents on / should return entries");
    {
        int found = 0;
        for (long i = 0; i + 3 <= n; i++)
            if (memcmp(buf + i, "bin", 3) == 0)
                found = 1;
        TEST_ASSERT(found, "the root should contain bin");
    }
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_open_dir_as_file(void) {
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY, 0);

    TEST_ASSERT(fd >= 0, "a directory can be opened");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_termios_get_default(void) {
    struct termios t;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCGETS, (long)&t), 0, "TCGETS on the console should succeed");
    TEST_ASSERT((t.c_oflag & ONLCR) != 0, "the console reports newline translation");
    TEST_ASSERT((t.c_lflag & (ICANON | ISIG | ECHO)) == (ICANON | ISIG | ECHO),
                "the shell starts programs in the usual line mode");
    TEST_ASSERT(t.c_cc[VMIN] == 1, "VMIN defaults to 1");
    return TEST_PASS;
}

static int test_termios_set_roundtrip(void) {
    struct termios before, now, changed;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCGETS, (long)&before), 0, "TCGETS should succeed");
    changed = before;
    changed.c_lflag |= ECHO;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCSETS, (long)&changed), 0, "TCSETS should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCGETS, (long)&now), 0, "TCGETS should succeed");
    TEST_ASSERT((now.c_lflag & ECHO) != 0, "the stored echo flag should read back");
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCSETS, (long)&before), 0, "restoring the attributes should succeed");
    return TEST_PASS;
}

static int test_termios_set_flush(void) {
    struct termios t;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCGETS, (long)&t), 0, "TCGETS should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCSETSF, (long)&t), 0, "TCSETSF should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCSETSW, (long)&t), 0, "TCSETSW should succeed");
    return TEST_PASS;
}

static int test_termios_bad_pointer(void) {
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCSETS, 0), -EFAULT, "TCSETS from NULL should return EFAULT");
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TCGETS, 0), -EFAULT, "TCGETS into NULL should return EFAULT");
    return TEST_PASS;
}

static int test_termios_fg_pgrp_roundtrip(void) {
    int before, set;

    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCGPGRP, (long)&before), 0,
                   "TIOCGPGRP should succeed");
    TEST_ASSERT_EQ(before, getpgrp(), "the shell put this program in the foreground");

    /* A 0 pgrp is invalid; TIOCSPGRP must reject it. */
    {
        int zero = 0;

        TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCSPGRP, (long)&zero), -EINVAL,
                       "TIOCSPGRP with pgrp 0 should return EINVAL");
    }

    /* A group without members cannot be in the foreground. */
    set = 12345;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCSPGRP, (long)&set), -ESRCH,
                   "TIOCSPGRP with an unused pgrp should return ESRCH");

    /* Set a group and read it back. */
    set = getpgrp();
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCSPGRP, (long)&set), 0,
                   "TIOCSPGRP should succeed");
    {
        int now = 0;

        TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCGPGRP, (long)&now), 0,
                       "TIOCGPGRP should succeed after setting");
        TEST_ASSERT_EQ(now, set, "the stored foreground group should read back");
    }

    /* Restore: clear back to 0. */
    set = 0;
    TEST_ASSERT_EQ(syscall3(SYS_ioctl, 1, TIOCSPGRP, (long)&set), -EINVAL,
                   "clearing to 0 stays invalid");
    return TEST_PASS;
}

static int test_dup3_same_fd_einval(void) {
    long ret = syscall3(SYS_dup3, 1, 1, 0);
    TEST_ASSERT_EQ(ret, -EINVAL, "dup3 with oldfd == newfd should return EINVAL");
    return TEST_PASS;
}

static int test_dup3_bad_flags(void) {
    long ret = syscall3(SYS_dup3, 1, 5, 0x1234);
    TEST_ASSERT_EQ(ret, -EINVAL, "dup3 with unknown flags should return EINVAL");
    return TEST_PASS;
}

static int test_dup3_invalid_old(void) {
    long ret = syscall3(SYS_dup3, 999, 5, 0);
    TEST_ASSERT_EQ(ret, -EBADF, "dup3 from invalid fd should return EBADF");
    return TEST_PASS;
}

static int test_dup3_cloexec_slot(void) {
    long ret = syscall3(SYS_dup3, 1, 20, O_CLOEXEC);
    TEST_ASSERT_EQ(ret, 20, "dup3 should return the requested slot");
    if (ret == 20) {
        long flags = syscall2(SYS_fcntl, 20, F_GETFD);
        TEST_ASSERT_EQ(flags, FD_CLOEXEC, "dup3 with O_CLOEXEC should set FD_CLOEXEC");
        syscall1(SYS_close, 20);
    }
    return TEST_PASS;
}

static int test_fcntl_getfd_setfd(void) {
    long before = syscall2(SYS_fcntl, 1, F_GETFD);
    TEST_ASSERT_EQ(before, 0, "stdout should not start close-on-exec");
    TEST_ASSERT_EQ(syscall3(SYS_fcntl, 1, F_SETFD, FD_CLOEXEC), 0, "F_SETFD should succeed");
    long after = syscall2(SYS_fcntl, 1, F_GETFD);
    TEST_ASSERT_EQ(after, FD_CLOEXEC, "F_GETFD should report FD_CLOEXEC");
    TEST_ASSERT_EQ(syscall3(SYS_fcntl, 1, F_SETFD, 0), 0, "F_SETFD should clear the flag");
    return TEST_PASS;
}

static int test_fcntl_dupfd(void) {
    long ret = syscall3(SYS_fcntl, 1, F_DUPFD, 30);
    TEST_ASSERT(ret >= 30, "F_DUPFD should return an fd at or above the minimum");
    if (ret >= 0)
        syscall1(SYS_close, ret);
    return TEST_PASS;
}

static int test_fcntl_invalid_fd(void) {
    long ret = syscall2(SYS_fcntl, 999, F_GETFD);
    TEST_ASSERT_EQ(ret, -EBADF, "fcntl on invalid fd should return EBADF");
    return TEST_PASS;
}

static int test_fcntl_unknown_cmd(void) {
    long ret = syscall3(SYS_fcntl, 1, 999, 0);
    TEST_ASSERT_EQ(ret, -EINVAL, "fcntl with unknown command should return EINVAL");
    return TEST_PASS;
}

static int test_dup2_libc(void) {
    int ret = dup2(1, 40);
    TEST_ASSERT_EQ(ret, 40, "dup2 should return exactly newfd");
    if (ret == 40)
        close(40);
    TEST_ASSERT_EQ(dup2(1, 1), 1, "dup2 with equal fds should return newfd");
    return TEST_PASS;
}

static int test_dup_invalid_fd(void) {
    long ret = syscall1(SYS_dup, 999);
    TEST_ASSERT_EQ(ret, -EBADF, "dup invalid fd should return EBADF");
    return TEST_PASS;
}

/* ===== ioctl ===== */

static int test_ioctl_basic(void) {
    /* ioctl on stdin - TCGETS should work on terminal */
    struct termios t;
    memset(&t, 0, sizeof(t));
    long ret = syscall3(SYS_ioctl, 0, TCGETS, (long)&t);
    /* Should succeed or return ENOTTY */
    TEST_ASSERT(ret == 0 || ret == -ENOTTY, "ioctl TCGETS should succeed or return ENOTTY");
    return TEST_PASS;
}

static int test_ioctl_invalid_fd(void) {
    long ret = syscall3(SYS_ioctl, 999, 0, 0);
    TEST_ASSERT_EQ(ret, -EBADF, "ioctl on invalid fd should return EBADF");
    return TEST_PASS;
}

/* ===== getdents ===== */

static int test_getdents_invalid_fd(void) {
    /* getdents on invalid fd should return EBADF */
    char buf[64];
    long ret = syscall3(SYS_getdents, 999, (long)buf, sizeof(buf));
    TEST_ASSERT_EQ(ret, -EBADF, "getdents on invalid fd should return EBADF");
    return TEST_PASS;
}

/* ===== filesystem reads, EOF, and directories ===== */

static int test_fs_read_full_equals_size(void) {
    /* Reading a whole file in small pieces must sum to exactly st_size, and
     * the next read returns 0 (EOF). */
    struct kstat st;
    char buf[8];
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);
    long total = 0;
    long n;

    TEST_ASSERT(fd >= 0, "open /bin/hello should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    TEST_ASSERT(st.size > 4, "the file has some bytes");

    while (total < (long)st.size) {
        n = syscall3(SYS_read, fd, (long)buf, sizeof(buf));
        TEST_ASSERT(n > 0, "a read inside the file returns data");
        TEST_ASSERT_LE(n, sizeof(buf), "a read returns at most the requested count");
        total += n;
    }

    TEST_ASSERT_EQ(total, (long)st.size, "chunks should sum to the file size");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), 0,
                   "read at EOF returns 0");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), 0,
                   "read stays 0 after EOF");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_read_dir_is_eisdir(void) {
    /* A read(2) on a directory file description must be refused. */
    struct kstat st;
    char buf[8];
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY, 0);

    TEST_ASSERT(fd >= 0, "open /bin should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0040000, "the opened file is a directory");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), -EISDIR,
                   "read from a directory should return EISDIR");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_open_directory_flag_regular(void) {
    /* O_DIRECTORY on a regular file must be rejected with ENOTDIR. */
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY | O_DIRECTORY, 0);

    TEST_ASSERT_EQ(fd, -ENOTDIR, "O_DIRECTORY on a regular file should return ENOTDIR");
    return TEST_PASS;
}

static int test_fs_open_directory_flag_dir(void) {
    /* O_DIRECTORY on a real directory succeeds and yields a directory fd. */
    struct kstat st;
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);

    TEST_ASSERT(fd >= 0, "O_DIRECTORY on a directory should succeed");
    char byte;

    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)&byte, 1), -EISDIR,
                   "reading a directory should return EISDIR");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0040000, "the mode says directory");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_stat_root_and_bin(void) {
    struct kstat st;

    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/", (long)&st), 0, "stat / should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0040000, "/ is a directory");
    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/bin", (long)&st), 0,
                   "stat /bin should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0040000, "/bin is a directory");
    return TEST_PASS;
}

static int test_fs_access_execute_and_mask(void) {
    /* X_OK alone (single root user) and bit masks must be accepted; a bit
     * outside R|W|X must be rejected with EINVAL. */
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", X_OK), 0,
                   "access X_OK should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", R_OK | X_OK), 0,
                   "access R_OK|X_OK should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin", R_OK), 0,
                   "access a directory with R_OK should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/bin/hello", 8), -EINVAL,
                   "access with an out-of-range mode bit should return EINVAL");
    TEST_ASSERT_EQ(syscall2(SYS_access, (long)"/no/such/dir", X_OK), -ENOENT,
                   "access X_OK on a missing file should return ENOENT");
    return TEST_PASS;
}

static int test_fs_lseek_past_eof_read_zero(void) {
    struct kstat st;
    char buf[8];
    long fd = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);
    long end;

    TEST_ASSERT(fd >= 0, "open /bin/hello should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    end = syscall3(SYS_lseek, fd, 0, SEEK_END);
    TEST_ASSERT_EQ(end, (long)st.size, "SEEK_END returns the file size");
    /* Seek well past EOF: reads return 0 rather than an error. */
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 100000, SEEK_SET), 100000,
                   "SEEK_SET past EOF should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), 0,
                   "read past EOF returns 0");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_independent_fd_positions(void) {
    /* Two descriptors on the same path have independent file positions. */
    char a = 0, b = 0;
    long fd1 = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);
    long fd2 = syscall3(SYS_open, (long)"/bin/hello", O_RDONLY, 0);

    TEST_ASSERT(fd1 >= 0 && fd2 >= 0, "both opens should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_read, fd1, (long)&a, 1), 1, "first fd read should succeed");
    /* fd2 is untouched by advancing fd1. */
    TEST_ASSERT_EQ(syscall3(SYS_read, fd2, (long)&b, 1), 1, "second fd read should succeed");
    TEST_ASSERT_EQ((unsigned char)a, 0x7f, "fd1 starts at the ELF magic");
    TEST_ASSERT_EQ((unsigned char)b, 0x7f, "fd2 also starts at the ELF magic");
    syscall1(SYS_close, fd1);
    syscall1(SYS_close, fd2);
    return TEST_PASS;
}

static int test_fs_getdents_bin_contains_hello(void) {
    char buf[2048];
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);
    long n;
    int found = 0;

    TEST_ASSERT(fd >= 0, "open /bin should succeed");
    while ((n = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf))) > 0)
        for (long i = 0; i + 5 <= n; i++)
            if (memcmp(buf + i, "hello", 5) == 0)
                found = 1;
    TEST_ASSERT_EQ(n, 0, "getdents on /bin should come to an end");
    TEST_ASSERT(found, "getdents on /bin should list hello");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_getdents_consumes(void) {
    /* Once a directory is exhausted, getdents returns 0. Reopening starts
     * again from the beginning. */
    char buf[2048];
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);
    long n1, n2;

    TEST_ASSERT(fd >= 0, "open /bin should succeed");
    n1 = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf));
    TEST_ASSERT(n1 > 0, "the first getdents returns entries");
    while ((n2 = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf))) > 0)
        ;
    TEST_ASSERT_EQ(n2, 0, "getdents on an exhausted dir returns 0");
    n2 = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf));
    TEST_ASSERT_EQ(n2, 0, "and it does so again");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(fd >= 0, "reopen /bin should succeed");
    n1 = syscall3(SYS_getdents, fd, (long)buf, sizeof(buf));
    TEST_ASSERT(n1 > 0, "a fresh fd sees the entries again");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_fs_fstat_dir_blocks(void) {
    /* A directory inode reports its block count. */
    struct kstat st;
    long fd = syscall3(SYS_open, (long)"/bin", O_RDONLY, 0);

    TEST_ASSERT(fd >= 0, "open /bin should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_fstat, fd, (long)&st), 0, "fstat should succeed");
    TEST_ASSERT(st.blocks > 0, "a non-empty directory occupies blocks");
    TEST_ASSERT_EQ(st.blksize, 4096, "the block size is the filesystem block size");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

/* ===== writable /tmp (ramfs) ===== */

static int test_tmp_write_roundtrip(void) {
    const char *msg = "hello from /tmp\n";
    char back[64];
    long fd;

    /* Create a file in the writable ramfs mount, write to it, read it back. */
    fd = syscall3(SYS_open, (long)"/tmp/roundtrip", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "creating /tmp/roundtrip should succeed");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)msg, 16), 16,
                   "writing 16 bytes should succeed");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/tmp/roundtrip", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopening /tmp/roundtrip should succeed");
    if (fd < 0)
        return TEST_PASS;
    memset(back, 0, sizeof(back));
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)back, sizeof(back)), 16,
                   "reading back the written bytes should succeed");
    TEST_ASSERT_EQ(memcmp(back, msg, 16), 0, "the read data should match what we wrote");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

static int test_tmp_write_grow_and_truncate(void) {
    /* 55 bytes -- longer than the initial 64-byte ramfs allocation. */
    const char *big = "HELLO WORLD, THIS STRING IS LONGER THAN THE FIRST WRITE";
    char back[64];
    long fd;

    /* Overwrite a file with a longer payload (ramfs grows the buffer), then
     * O_TRUNC and rewrite disturbs nothing from before. */
    fd = syscall3(SYS_open, (long)"/tmp/grow", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "creating /tmp/grow should succeed");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT(syscall3(SYS_write, fd, (long)big, 55) == 55,
                "a long write should land in full");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/tmp/grow", O_TRUNC | O_WRONLY, 0);
    TEST_ASSERT(fd >= 0, "reopening with O_TRUNC should succeed");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)"x", 1), 1,
                   "writing after O_TRUNC should succeed");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/tmp/grow", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopening /tmp/grow for read should succeed");
    if (fd < 0)
        return TEST_PASS;
    memset(back, 0, sizeof(back));
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)back, sizeof(back)), 1,
                   "the truncated file holds only the new byte");
    TEST_ASSERT_EQ(back[0], 'x', "the new byte is what we wrote");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

/* ===== mutating path operations ===== */

static int test_mkdir_mixed(void) {
    /* A fresh name in the writable /tmp mount is created; an existing one is
     * refused with EEXIST. Repeated mkdir on the fresh name after creation
     * must also be EEXIST. */
    long rc = syscall2(SYS_mkdir, (long)"/tmp/mkd", 0755);
    TEST_ASSERT_EQ(rc, 0, "mkdir /tmp/mkd should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/tmp/mkd", 0755), -EEXIST,
                   "mkdir an existing dir should return EEXIST");
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/root_new", 0755), 0,
                   "mkdir on the root should succeed");
    TEST_ASSERT_EQ(syscall1(SYS_rmdir, (long)"/root_new"), 0,
                   "rmdir of the created dir should succeed");
    return TEST_PASS;
}

static int test_rmdir_and_unlink(void) {
    /* rmdir succeeds on an empty directory, unlink succeeds on a file, and
     * the type mismatch is refused. Check the mismatch while the object
     * still exists, before removing it. */
    long fd = syscall3(SYS_open, (long)"/tmp/rd_file", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/rd_file should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);

    /* File present: rmdir on it must refuse (the file is not a dir). */
    TEST_ASSERT_EQ(syscall1(SYS_rmdir, (long)"/tmp/rd_file"), -ENOTDIR,
                   "rmdir on a file is ENOTDIR");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/rd_file"), 0,
                   "unlink /tmp/rd_file should succeed");

    /* Directory present: unlink on it must refuse; rmdir succeeds. */
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/tmp/rd_dir", 0755), 0,
                   "mkdir /tmp/rd_dir should succeed");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/rd_dir"), -EISDIR,
                   "unlink on a directory is EISDIR");
    TEST_ASSERT_EQ(syscall1(SYS_rmdir, (long)"/tmp/rd_dir"), 0,
                   "rmdir /tmp/rd_dir (empty) should succeed");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/no/such"), -ENOENT,
                   "unlink a missing file is ENOENT");
    return TEST_PASS;
}

static int test_rmdir_nonempty(void) {
    /* A directory that still holds entries cannot be removed. */
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/tmp/ne", 0755), 0,
                   "mkdir /tmp/ne should succeed");
    long fd = syscall3(SYS_open, (long)"/tmp/ne/f", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/ne/f should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    TEST_ASSERT_EQ(syscall1(SYS_rmdir, (long)"/tmp/ne"), -ENOTEMPTY,
                   "rmdir a non-empty dir should return ENOTEMPTY");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/ne/f"), 0,
                   "drop the file first");
    TEST_ASSERT_EQ(syscall1(SYS_rmdir, (long)"/tmp/ne"), 0,
                   "rmdir now succeeds");
    return TEST_PASS;
}

static int test_rename_move_and_replace(void) {
    /* rename moves a file between names in /tmp, not between filesystems. */
    long fd = syscall3(SYS_open, (long)"/tmp/rn_a", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/rn_a should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    TEST_ASSERT_EQ(syscall2(SYS_rename, (long)"/tmp/rn_a", (long)"/tmp/rn_b"), 0,
                   "rename /tmp/rn_a -> /tmp/rn_b should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_rename, (long)"/tmp/rn_a", (long)"/tmp/rn_c"),
                   -ENOENT, "rename a missing source is ENOENT");
    TEST_ASSERT_EQ(syscall2(SYS_rename, (long)"/tmp/rn_b", (long)"/x"),
                   -EXDEV, "rename onto another filesystem is EXDEV");

    /* An existing target is replaced. */
    fd = syscall3(SYS_open, (long)"/tmp/rn_c", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/rn_c should succeed");
    if (fd >= 0) {
        syscall3(SYS_write, fd, (long)"new", 3);
        syscall1(SYS_close, fd);
    }
    TEST_ASSERT_EQ(syscall2(SYS_rename, (long)"/tmp/rn_c", (long)"/tmp/rn_b"),
                   0, "rename over an existing file should succeed");
    struct kstat st;
    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/tmp/rn_b", (long)&st), 0,
                   "the target name still exists");
    TEST_ASSERT_EQ((long)st.size, 3, "the target is the renamed file");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/rn_b"), 0,
                   "one unlink removes the target");
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/rn_b"), -ENOENT,
                   "the replaced file left no second entry");
    return TEST_PASS;
}

static int test_symlink_readlink(void) {
    /* A symlink is created and readlink returns its target bytes. */
    long fd = syscall3(SYS_open, (long)"/tmp/sl_tgt", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/sl_tgt should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    TEST_ASSERT_EQ(syscall2(SYS_symlink, (long)"/tmp/sl_tgt", (long)"/tmp/sl"), 0,
                   "symlink /tmp/sl -> /tmp/sl_tgt should succeed");
    char buf[64];
    long n = syscall3(SYS_readlink, (long)"/tmp/sl", (long)buf, sizeof(buf));
    TEST_ASSERT_EQ(n, 11, "readlink returns the target length");
    TEST_ASSERT_EQ(memcmp(buf, "/tmp/sl_tgt", 11), 0,
                   "readlink returns the target bytes");
    return TEST_PASS;
}

static int test_chmod_chown_truncate(void) {
    /* chmod and chown use the setattr op; truncate changes size through the
     * truncate op. All on /tmp, the writable mount. */
    long fd = syscall3(SYS_open, (long)"/tmp/attr", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/attr should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    TEST_ASSERT_EQ(syscall2(SYS_chmod, (long)"/tmp/attr", 0600), 0,
                   "chmod /tmp/attr should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_chown, (long)"/tmp/attr", 1000, 1000), 0,
                   "chown /tmp/attr should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_truncate, (long)"/tmp/attr", 0), 0,
                   "truncate /tmp/attr to 0 should succeed");
    return TEST_PASS;
}

static int test_link_hard_link(void) {
    /* link(2) adds a second name sharing the inode; unlinking one name leaves
     * the other readable. */
    long fd = syscall3(SYS_open, (long)"/tmp/hl_a", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/hl_a should succeed");
    if (fd >= 0) {
        TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)"hi", 2), 2,
                       "write to the first name should succeed");
        syscall1(SYS_close, fd);
    }

    TEST_ASSERT_EQ(syscall2(SYS_link, (long)"/tmp/hl_a", (long)"/tmp/hl_b"), 0,
                   "link /tmp/hl_b -> /tmp/hl_a should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_link, (long)"/tmp/hl_a", (long)"/tmp/hl_b"),
                   -EEXIST, "linking an existing name is EEXIST");

    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/hl_a"), 0,
                   "unlink the first name should succeed");

    char buf[4];
    fd = syscall3(SYS_open, (long)"/tmp/hl_b", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "the surviving name still opens");
    if (fd >= 0) {
        memset(buf, 0, sizeof(buf));
        TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, sizeof(buf)), 2,
                       "the surviving name still reads the data");
        TEST_ASSERT_EQ(memcmp(buf, "hi", 2), 0, "the data matches");
        syscall1(SYS_close, fd);
    }
    TEST_ASSERT_EQ(syscall1(SYS_unlink, (long)"/tmp/hl_b"), 0,
                   "unlink the second name should succeed");
    return TEST_PASS;
}

static int test_lstat_vs_stat(void) {
    /* On a symlink, stat follows to the target (a regular file) while lstat
     * reports the link itself. The kstat mode's file-type bits differ. */
    long fd = syscall3(SYS_open, (long)"/tmp/ls_tgt", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/ls_tgt should succeed");
    if (fd >= 0)
        syscall1(SYS_close, fd);
    TEST_ASSERT_EQ(syscall2(SYS_symlink, (long)"/tmp/ls_tgt", (long)"/tmp/ls"), 0,
                   "symlink /tmp/ls -> /tmp/ls_tgt should succeed");

    struct kstat s, l;
    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/tmp/ls", (long)&s), 0,
                   "stat follows the symlink");
    TEST_ASSERT_EQ(syscall2(SYS_lstat, (long)"/tmp/ls", (long)&l), 0,
                   "lstat does not follow the symlink");
    TEST_ASSERT_EQ((l.mode & 0170000), 0120000, "lstat sees a symlink type");
    TEST_ASSERT_EQ((s.mode & 0170000), 0100000, "stat sees the target file type");
    return TEST_PASS;
}

/* ===== fd-based metadata ===== */

static int test_fchmod_fchown(void) {
    /* fchmod/fchown act on an open descriptor, so the mode and owner change
     * without needing a path. */
    long fd = syscall3(SYS_open, (long)"/tmp/fdattr", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/fdattr should succeed");
    if (fd < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall2(SYS_fchmod, fd, 0600), 0,
                   "fchmod on the open fd should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_fchown, fd, 1000, 1000), 0,
                   "fchown on the open fd should succeed");
    syscall1(SYS_close, fd);

    struct kstat st;
    TEST_ASSERT_EQ(syscall2(SYS_stat, (long)"/tmp/fdattr", (long)&st), 0,
                   "stat /tmp/fdattr should succeed");
    TEST_ASSERT_EQ(st.mode & 07777, 0600, "the mode changed via fchmod");
    TEST_ASSERT_EQ(st.uid, 1000, "the uid changed via fchown");
    TEST_ASSERT_EQ(st.gid, 1000, "the gid changed via fchown");
    TEST_ASSERT_EQ(syscall2(SYS_fchmod, 999, 0600), -EBADF,
                   "fchmod on a bad fd is EBADF");
    return TEST_PASS;
}

/* ===== fd-based cwd ===== */

static int test_fchdir(void) {
    char cwd[256];
    long fd;

    /* Create a directory to chdir into by fd. */
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/tmp/fdcd", 0755), 0,
                   "mkdir /tmp/fdcd should succeed");
    fd = syscall3(SYS_open, (long)"/tmp/fdcd", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(fd >= 0, "open the directory should succeed");
    if (fd < 0)
        return TEST_PASS;

    TEST_ASSERT_EQ(syscall1(SYS_fchdir, fd), 0,
                   "fchdir to the fd should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed after fchdir");
    TEST_ASSERT_EQ(strcmp(cwd, "/tmp/fdcd"), 0,
                   "cwd should now be /tmp/fdcd");
    syscall1(SYS_close, fd);

    /* Restore the cwd to the root so the suite stays put. */
    TEST_ASSERT_EQ(syscall1(SYS_chdir, (long)"/"), 0,
                   "chdir back to / should succeed");
    TEST_ASSERT_EQ(syscall2(SYS_getcwd, (long)cwd, sizeof(cwd)), 0,
                   "getcwd should succeed");
    TEST_ASSERT_EQ(strcmp(cwd, "/"), 0, "cwd should be back at /");
    TEST_ASSERT_EQ(syscall1(SYS_fchdir, 999), -EBADF,
                   "fchdir on a bad fd is EBADF");
    return TEST_PASS;
}

/* ===== dirfd-relative stat ===== */

static int test_fstatat(void) {
    struct kstat st;
    long fd;

    /* AT_FDCWD behaves like stat against the cwd. */
    TEST_ASSERT_EQ(syscall4(SYS_fstatat, AT_FDCWD, (long)"/bin", (long)&st, 0),
                   0, "fstatat AT_FDCWD should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0040000, "/bin is a directory");

    /* Relative to an open directory fd. */
    fd = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(fd >= 0, "open /bin should succeed");
    if (fd >= 0) {
        TEST_ASSERT_EQ(syscall4(SYS_fstatat, fd, (long)"hello", (long)&st, 0),
                       0, "fstatat relative to the /bin fd should succeed");
        TEST_ASSERT_EQ(st.mode & 0170000, 0100000, "hello is a regular file");
        syscall1(SYS_close, fd);
    }

    /* AT_SYMLINK_NOFOLLOW reports the link, not its target. */
    long t = syscall3(SYS_open, (long)"/tmp/fa_tgt", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(t >= 0, "create /tmp/fa_tgt should succeed");
    if (t >= 0)
        syscall1(SYS_close, t);
    TEST_ASSERT_EQ(syscall2(SYS_symlink, (long)"/tmp/fa_tgt", (long)"/tmp/fa"), 0,
                   "symlink /tmp/fa should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_fstatat, AT_FDCWD, (long)"/tmp/fa",
                            (long)&st, AT_SYMLINK_NOFOLLOW),
                   0, "fstatat with AT_SYMLINK_NOFOLLOW should succeed");
    TEST_ASSERT_EQ(st.mode & 0170000, 0120000, "the nofollow stat is a symlink");

    return TEST_PASS;
}

static int test_dirfd_errors(void) {
    /* A plain file fd used as a dirfd is ENOTDIR, not EBADF. */
    struct kstat st;
    long ff = syscall3(SYS_open, (long)"/tmp/nodir", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(ff >= 0, "create /tmp/nodir should succeed");
    if (ff < 0)
        return TEST_PASS;
    TEST_ASSERT_EQ(syscall4(SYS_fstatat, ff, (long)"x", (long)&st, 0),
                   -ENOTDIR, "fstatat with a non-directory dirfd is ENOTDIR");
    long o = syscall4(SYS_openat, ff, (long)"x", O_RDONLY, 0);
    TEST_ASSERT_EQ(o, -ENOTDIR, "openat with a non-directory dirfd is ENOTDIR");
    TEST_ASSERT_EQ(syscall4(SYS_fstatat, 999, (long)"x", (long)&st, 0),
                   -EBADF, "fstatat with a bad dirfd is EBADF");
    syscall1(SYS_close, ff);
    return TEST_PASS;
}

/* ===== dirfd-relative open ===== */

static int test_openat(void) {
    long fd;

    /* openat relative to the /bin directory fd: open hello. */
    long dir = syscall3(SYS_open, (long)"/bin", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(dir >= 0, "open /bin should succeed");
    if (dir < 0)
        return TEST_PASS;
    fd = syscall4(SYS_openat, dir, (long)"hello", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "openat hello relative to /bin should succeed");
    if (fd >= 0) {
        char magic[4] = {0};
        TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)magic, 4), 4,
                       "read the first bytes of hello");
        TEST_ASSERT_EQ((unsigned char)magic[0], 0x7f,
                       "hello is an ELF file");
        syscall1(SYS_close, fd);
    }
    syscall1(SYS_close, dir);

    /* openat with O_CREAT relative to a /tmp dir fd creates there. */
    TEST_ASSERT_EQ(syscall2(SYS_mkdir, (long)"/tmp/oat", 0755), 0,
                   "mkdir /tmp/oat should succeed");
    dir = syscall3(SYS_open, (long)"/tmp/oat", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(dir >= 0, "open /tmp/oat should succeed");
    if (dir >= 0) {
        fd = syscall4(SYS_openat, dir, (long)"newfile",
                      O_CREAT | O_WRONLY, 0644);
        TEST_ASSERT(fd >= 0, "openat O_CREAT relative to the dir should succeed");
        if (fd >= 0)
            syscall1(SYS_close, fd);
        syscall1(SYS_close, dir);
    }
    return TEST_PASS;
}

/* ===== positional I/O ===== */

static int test_pread_pwrite(void) {
    const char *payload = "0123456789";
    char buf[16];

    long fd = syscall3(SYS_open, (long)"/tmp/pos", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/pos should succeed");
    if (fd < 0)
        return TEST_PASS;

    /* Write a 10-byte payload, then advance f_pos to the end as a plain write
     * would. */
    TEST_ASSERT_EQ(syscall3(SYS_write, fd, (long)payload, 10), 10,
                   "write the full payload");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 0, 2), 10,
                   "seek to the end (SEEK_END)");

    /* pwrite at offset 0 must not touch f_pos. */
    TEST_ASSERT_EQ(syscall4(SYS_pwrite, fd, (long)"A", 1, 0), 1,
                   "pwrite at offset 0");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/tmp/pos", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopen /tmp/pos for read should succeed");
    if (fd < 0)
        return TEST_PASS;

    memset(buf, 0, sizeof(buf));
    /* pread at offset 1...3 reads '1','2' while f_pos stays 0. */
    TEST_ASSERT_EQ(syscall4(SYS_pread, fd, (long)buf, 2, 1), 2,
                   "pread 2 bytes at offset 1");
    TEST_ASSERT_EQ(memcmp(buf, "12", 2), 0, "pread returned bytes 1..2");
    TEST_ASSERT_EQ(syscall4(SYS_pread, fd, (long)buf, 1, 0), 1,
                   "pread 1 byte at offset 0");
    TEST_ASSERT_EQ(buf[0], 'A', "the pwrite-overwritten first byte shows");

    /* A normal read still starts at offset 0 (f_pos was never moved). */
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQ(syscall3(SYS_read, fd, (long)buf, 1), 1,
                   "plain read returns the first byte");
    TEST_ASSERT_EQ(buf[0], 'A', "f_pos is still at 0 after preads");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

/* ===== vectored I/O ===== */

static int test_readv_writev(void) {
    const char *payload = "VECTORY!";
    struct iovec iov[3];
    char a[3], b[3], c[4];

    long fd = syscall3(SYS_open, (long)"/tmp/vec", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/vec should succeed");
    if (fd < 0)
        return TEST_PASS;

    /* Scatter-write "VEC" + "TOR" + "Y!" from three segments. */
    iov[0].iov_base = (void *)payload;
    iov[0].iov_len = 3;
    iov[1].iov_base = (void *)(payload + 3);
    iov[1].iov_len = 3;
    iov[2].iov_base = (void *)(payload + 6);
    iov[2].iov_len = 2;
    TEST_ASSERT_EQ(syscall3(SYS_writev, fd, (long)iov, 3), 8,
                   "writev scatters all segments");
    syscall1(SYS_close, fd);

    /* Gather-read back into three buffers. */
    fd = syscall3(SYS_open, (long)"/tmp/vec", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopen /tmp/vec for read should succeed");
    if (fd < 0)
        return TEST_PASS;
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    memset(c, 0, sizeof(c));
    iov[0].iov_base = a;
    iov[0].iov_len = sizeof(a);
    iov[1].iov_base = b;
    iov[1].iov_len = sizeof(b);
    iov[2].iov_base = c;
    iov[2].iov_len = sizeof(c);
    TEST_ASSERT_EQ(syscall3(SYS_readv, fd, (long)iov, 3), 8,
                   "readv gathers the whole file");
    TEST_ASSERT_EQ(memcmp(a, "VEC", 3), 0, "segment 0");
    TEST_ASSERT_EQ(memcmp(b, "TOR", 3), 0, "segment 1");
    TEST_ASSERT_EQ(memcmp(c, "Y!", 2), 0, "segment 2");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

/* ===== dirfd-relative mutation ===== */

static int test_mkdirat_unlinkat_renameat(void) {
    /* mkdirat /tmp/at creates under it; unlinkat AT_REMOVEDIR removes it. */
    long dir = syscall3(SYS_open, (long)"/tmp", O_RDONLY | O_DIRECTORY, 0);
    TEST_ASSERT(dir >= 0, "open /tmp should succeed");
    if (dir < 0)
        return TEST_PASS;

    TEST_ASSERT_EQ(syscall3(SYS_mkdirat, dir, (long)"atd", 0755), 0,
                   "mkdirat /tmp/atd should succeed");

    /* renameat from atd2 -> atd3 under the same dirfd. */
    TEST_ASSERT_EQ(syscall3(SYS_mkdirat, dir, (long)"atd2", 0755), 0,
                   "mkdirat /tmp/atd2 should succeed");
    TEST_ASSERT_EQ(syscall4(SYS_renameat, dir, (long)"atd2", dir, (long)"atd3"),
                   0, "renameat atd2 -> atd3 should succeed");

    /* unlinkat AT_REMOVEDIR acts like rmdir. */
    TEST_ASSERT_EQ(syscall3(SYS_unlinkat, dir, (long)"atd", AT_REMOVEDIR), 0,
                   "unlinkat AT_REMOVEDIR removes the empty dir");
    /* Without AT_REMOVEDIR a directory is refused (EISDIR). */
    TEST_ASSERT_EQ(syscall3(SYS_unlinkat, dir, (long)"atd3", 0), -EISDIR,
                   "unlinkat without AT_REMOVEDIR refuses a directory");
    TEST_ASSERT_EQ(syscall3(SYS_unlinkat, dir, (long)"atd3", AT_REMOVEDIR), 0,
                   "unlinkat AT_REMOVEDIR removes atd3");
    syscall1(SYS_close, dir);
    return TEST_PASS;
}

static int test_preadv_pwritev(void) {
    const char *payload = "ABCDEFGHIJ";
    struct iovec iov[2];
    char a[3], b[8];

    long fd = syscall3(SYS_open, (long)"/tmp/pv", O_CREAT | O_WRONLY, 0644);
    TEST_ASSERT(fd >= 0, "create /tmp/pv should succeed");
    if (fd < 0)
        return TEST_PASS;

    /* Positional scatter-write: "ABC" at 2, "DEFGHI" after it. */
    iov[0].iov_base = (void *)payload;
    iov[0].iov_len = 3;
    iov[1].iov_base = (void *)(payload + 3);
    iov[1].iov_len = 6;
    TEST_ASSERT_EQ(syscall4(SYS_pwritev, fd, (long)iov, 2, 2), 9,
                   "pwritev writes both segments at the fixed offset");

    /* The descriptor position is untouched: a plain lseek+write would have
     * moved it, but pwritev must not. */
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 0, 1), 0,
                   "f_pos is still 0 after pwritev");
    syscall1(SYS_close, fd);

    fd = syscall3(SYS_open, (long)"/tmp/pv", O_RDONLY, 0);
    TEST_ASSERT(fd >= 0, "reopen /tmp/pv for read should succeed");
    if (fd < 0)
        return TEST_PASS;
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    iov[0].iov_base = a;
    iov[0].iov_len = 3;
    iov[1].iov_base = b;
    iov[1].iov_len = 6;
    TEST_ASSERT_EQ(syscall4(SYS_preadv, fd, (long)iov, 2, 2), 9,
                   "preadv gathers 9 bytes at the fixed offset");
    TEST_ASSERT_EQ(memcmp(a, "ABC", 3), 0, "segment 0 at offset 2");
    TEST_ASSERT_EQ(memcmp(b, "DEFGHI", 6), 0, "segment 1 after segment 0");
    TEST_ASSERT_EQ(syscall3(SYS_lseek, fd, 0, 1), 0,
                   "f_pos is still 0 after preadv");
    syscall1(SYS_close, fd);
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

struct test_suite test_file_syscalls = {
    .name = "File Syscalls",
    .cases = (struct test_case[]) {
        { "open_basic", test_open_basic, false },
        { "open_excl_existing", test_open_excl_existing, false },
        { "open_nonexistent", test_open_nonexistent, false },
        { "open_invalid_flags", test_open_invalid_flags, false },
        { "close_invalid_fd", test_close_invalid_fd, false },
        { "close_stdin_stdout_stderr", test_close_stdin_stdout_stderr, true },
        { "write_stdout", test_write_stdout, false },
        { "write_stderr", test_write_stderr, false },
        { "write_invalid_fd", test_write_invalid_fd, false },
        { "write_zero_length", test_write_zero_length, false },
        { "write_null_buffer", test_write_null_buffer, false },
        { "read_stdin", test_read_stdin, false },
        { "read_invalid_fd", test_read_invalid_fd, false },
        { "read_zero_length", test_read_zero_length, false },
        { "read_null_buffer", test_read_null_buffer, false },
        { "lseek_console", test_lseek_console, false },
        { "lseek_invalid_whence", test_lseek_invalid_whence, false },
        { "lseek_negative_offset", test_lseek_negative_offset, false },
        { "fstat_stdout", test_fstat_stdout, false },
        { "fstat_invalid_fd", test_fstat_invalid_fd, false },
        { "dup_basic", test_dup_basic, false },
        { "dup_invalid_fd", test_dup_invalid_fd, false },
        { "fs_open_and_read", test_fs_open_and_read, false },
        { "fs_open_cloexec", test_fs_open_cloexec, false },
        { "fs_lseek", test_fs_lseek, false },
        { "fs_fstat", test_fs_fstat, false },
        { "fs_stat_access", test_fs_stat_access, false },
        { "fs_chdir_getcwd", test_fs_chdir_getcwd, false },
        { "fs_write_roundtrip", test_fs_write_roundtrip, false },
        { "fs_open_missing", test_fs_open_missing, false },
        { "fs_getdents_root", test_fs_getdents_root, false },
        { "fs_open_dir_as_file", test_fs_open_dir_as_file, false },
        { "termios_get_default", test_termios_get_default, false },
        { "termios_set_roundtrip", test_termios_set_roundtrip, false },
        { "termios_set_flush", test_termios_set_flush, false },
        { "termios_bad_pointer", test_termios_bad_pointer, false },
        { "termios_fg_pgrp_roundtrip", test_termios_fg_pgrp_roundtrip, false },
        { "dup3_same_fd_einval", test_dup3_same_fd_einval, false },
        { "dup3_bad_flags", test_dup3_bad_flags, false },
        { "dup3_invalid_old", test_dup3_invalid_old, false },
        { "dup3_cloexec_slot", test_dup3_cloexec_slot, false },
        { "fcntl_getfd_setfd", test_fcntl_getfd_setfd, false },
        { "fcntl_dupfd", test_fcntl_dupfd, false },
        { "fcntl_invalid_fd", test_fcntl_invalid_fd, false },
        { "fcntl_unknown_cmd", test_fcntl_unknown_cmd, false },
        { "dup2_libc", test_dup2_libc, false },
        { "ioctl_basic", test_ioctl_basic, false },
        { "ioctl_invalid_fd", test_ioctl_invalid_fd, false },
        { "getdents_invalid_fd", test_getdents_invalid_fd, false },
        { "fs_read_full_equals_size", test_fs_read_full_equals_size, false },
        { "fs_read_dir_is_eisdir", test_fs_read_dir_is_eisdir, false },
        { "fs_open_directory_flag_regular", test_fs_open_directory_flag_regular, false },
        { "fs_open_directory_flag_dir", test_fs_open_directory_flag_dir, false },
        { "fs_stat_root_and_bin", test_fs_stat_root_and_bin, false },
        { "fs_access_execute_and_mask", test_fs_access_execute_and_mask, false },
        { "fs_lseek_past_eof_read_zero", test_fs_lseek_past_eof_read_zero, false },
        { "fs_independent_fd_positions", test_fs_independent_fd_positions, false },
        { "fs_getdents_bin_contains_hello", test_fs_getdents_bin_contains_hello, false },
        { "fs_getdents_consumes", test_fs_getdents_consumes, false },
        { "fs_fstat_dir_blocks", test_fs_fstat_dir_blocks, false },
        { "tmp_write_roundtrip", test_tmp_write_roundtrip, false },
        { "tmp_write_grow_and_truncate", test_tmp_write_grow_and_truncate, false },
        { "mkdir_mixed", test_mkdir_mixed, false },
        { "rmdir_and_unlink", test_rmdir_and_unlink, false },
        { "rmdir_nonempty", test_rmdir_nonempty, false },
        { "rename_move_and_replace", test_rename_move_and_replace, false },
        { "symlink_readlink", test_symlink_readlink, false },
        { "chmod_chown_truncate", test_chmod_chown_truncate, false },
        { "link_hard_link", test_link_hard_link, false },
        { "lstat_vs_stat", test_lstat_vs_stat, false },
        { "fchmod_fchown", test_fchmod_fchown, false },
        { "fchdir", test_fchdir, false },
        { "fstatat", test_fstatat, false },
        { "dirfd_errors", test_dirfd_errors, false },
        { "openat", test_openat, false },
        { "pread_pwrite", test_pread_pwrite, false },
        { "readv_writev", test_readv_writev, false },
        { "mkdirat_unlinkat_renameat", test_mkdirat_unlinkat_renameat, false },
        { "preadv_pwritev", test_preadv_pwritev, false },
    },
    .num_cases = 79,
};