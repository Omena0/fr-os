/*
 * test_mount.c - mount(2), umount2(2), statfs(2) and block devices in /dev.
 *
 * Mounts are for the whole system, so each case runs in the runner itself and removes
 * what it has mounted. The directory for them is in /tmp.
 */
#include "test_framework.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define A "/tmp/mount_a"
#define B "/tmp/mount_b"

#define OK(call, what)         TEST_ASSERT_EQ((int)(call), 0, what)
#define FAILS(call, err, what) \
    TEST_ASSERT_EQ((int)((call) < 0 ? errno : 0), (err), what)

static bool put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);

    return fd >= 0 && close(fd) == 0 && ok;
}

static bool has(const char *path, const char *text)
{
    char buf[64];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof(buf));

    if (fd >= 0)
        close(fd);
    return n == (ssize_t)strlen(text) && !memcmp(buf, text, (size_t)n);
}

static bool exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* ---------------------------------------------------------------- mounting -- */

static int test_mount_basic(void)
{
    struct stat under, over, up, tmp;

    OK(mkdir(A, 0755), "mkdir");
    TEST_ASSERT(put(A "/hidden", "x"), "a file below");
    OK(stat(A, &under), "stat");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    OK(stat(A, &over), "stat of the root of the mount");
    TEST_ASSERT(over.st_dev != under.st_dev, "another filesystem has another st_dev");
    TEST_ASSERT(!exists(A "/hidden"), "what was there is hidden");
    TEST_ASSERT(put(A "/f", "new"), "write there");
    OK(stat(A "/..", &up), "stat of ..");
    OK(stat("/tmp", &tmp), "stat");
    TEST_ASSERT(up.st_ino == tmp.st_ino && up.st_dev == tmp.st_dev, ".. leaves the mount");
    FAILS(rename(A "/f", "/tmp/mount_f"), EXDEV, "rename to another mount");
    FAILS(link(A "/f", "/tmp/mount_f"), EXDEV, "link to another mount");
    FAILS(rmdir(A), EBUSY, "remove a mountpoint");

    OK(umount(A), "umount");
    TEST_ASSERT(exists(A "/hidden") && !exists(A "/f"), "it is as before");
    FAILS(umount(A), EINVAL, "umount where nothing is mounted");
    OK(unlink(A "/hidden"), "unlink");
    OK(rmdir(A), "rmdir");
    return TEST_PASS;
}

static int test_mount_errors(void)
{
    OK(mkdir(A, 0755), "mkdir");
    TEST_ASSERT(put(A "/f", "x"), "create");
    FAILS(mount("none", A, "nonsense", 0, NULL), ENODEV, "an unknown type");
    FAILS(mount("none", A, NULL, 0, NULL), ENODEV, "no type");
    FAILS(mount("none", A "/f", "ramfs", 0, NULL), ENOTDIR, "on a file");
    FAILS(mount("none", A "/no", "ramfs", 0, NULL), ENOENT, "on nothing");
    FAILS(mount("none", A, "ramfs", 1ul << 30, NULL), EINVAL, "an unknown flag");
    FAILS(mount("none", (char *)16, "ramfs", 0, NULL), EFAULT, "a bad pointer");
    FAILS(mount("/dev/null", A, "ext4", 0, NULL), ENOTBLK, "a character device");
    FAILS(mount("/dev/no", A, "ext4", 0, NULL), ENOENT, "a device that is not there");
    FAILS(mount(A, B, NULL, MS_BIND, NULL), ENOENT, "bind to nothing");
    FAILS(mount(NULL, A, NULL, MS_REMOUNT, NULL), EINVAL, "remount of no mount");
    FAILS(umount("/"), EBUSY, "the root");
    FAILS(umount2(A, 0x80), EINVAL, "an unknown flag");
    OK(unlink(A "/f"), "unlink");
    OK(rmdir(A), "rmdir");
    return TEST_PASS;
}

static int test_mount_busy(void)
{
    char cwd[64];
    int fd;

    OK(mkdir(A, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    TEST_ASSERT(put(A "/f", "data"), "create");
    fd = open(A "/f", O_RDONLY);
    FAILS(umount(A), EBUSY, "an open file");
    close(fd);
    OK(chdir(A), "chdir");
    FAILS(umount(A), EBUSY, "a working directory");
    OK(chdir("/"), "chdir");
    OK(mkdir(A "/sub", 0755), "mkdir");
    OK(mount("none", A "/sub", "ramfs", 0, NULL), "mount inside");
    FAILS(umount(A), EBUSY, "another mount on it");

    /* Everything goes at once, and what is open stays. */
    fd = open(A "/f", O_RDWR);
    OK(chdir(A "/sub"), "chdir");
    OK(umount2(A, MNT_DETACH), "detach");
    TEST_ASSERT(!exists(A "/f") && !exists(A "/sub"), "both are out of the tree");
    TEST_ASSERT_EQ((int)pwrite(fd, "DA", 2, 0), 2, "the open file works");
    FAILS(getcwd(cwd, sizeof(cwd)) ? 0 : -1, ENOENT, "no path leads here");
    OK(chdir(".."), ".. of a mount without a place");
    TEST_ASSERT(put("g", "x"), "the working directory works");
    OK(chdir("/"), "chdir");
    OK(close(fd), "close");
    OK(rmdir(A), "the mountpoint is free");
    return TEST_PASS;
}

static int test_mount_stack(void)
{
    OK(mkdir(A, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    TEST_ASSERT(put(A "/one", "1"), "create");
    OK(mount("none", A, "ramfs", 0, NULL), "mount over it");
    TEST_ASSERT(!exists(A "/one"), "the upper one is seen");
    TEST_ASSERT(put(A "/two", "2"), "create");
    OK(chdir(A), "chdir");
    TEST_ASSERT(has("two", "2") && exists("../mount_a/two"), ".. goes through both");
    OK(chdir("/"), "chdir");
    OK(umount(A), "umount");
    TEST_ASSERT(has(A "/one", "1") && !exists(A "/two"), "the lower one is back");
    OK(umount(A), "umount");
    OK(rmdir(A), "rmdir");
    return TEST_PASS;
}

/* -------------------------------------------------------- bind, move, flags -- */

static int test_mount_bind(void)
{
    char cwd[64];

    OK(mkdir(A, 0755), "mkdir");
    OK(mkdir(B, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    OK(mkdir(A "/dir", 0755), "mkdir");
    OK(mkdir(A "/dir/sub", 0755), "mkdir");
    OK(mount("none", A "/dir/sub", "ramfs", 0, NULL), "mount inside");
    TEST_ASSERT(put(A "/dir/f", "same") && put(A "/dir/sub/deep", "deep"), "create");

    OK(mount(A "/dir", B, NULL, MS_BIND, NULL), "bind a directory");
    TEST_ASSERT(has(B "/f", "same"), "the same file");
    TEST_ASSERT(exists(B "/sub") && !exists(B "/sub/deep"), "without the mount below");
    TEST_ASSERT(put(B "/f", "changed") && has(A "/dir/f", "changed"), "both ways");
    FAILS(rename(B "/f", A "/dir/g"), EXDEV, "the same filesystem but another mount");
    OK(chdir(B "/sub"), "chdir");
    TEST_ASSERT(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, B "/sub"), "the path it came by");
    OK(chdir("../.."), "chdir");
    TEST_ASSERT(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/tmp"), ".. ends at the mount");
    OK(chdir("/"), "chdir");
    OK(umount(B), "umount");

    OK(mount(A "/dir", B, NULL, MS_BIND | MS_REC, NULL), "bind with what is below");
    TEST_ASSERT(has(B "/sub/deep", "deep"), "the mount below came along");
    FAILS(umount(B), EBUSY, "so this is busy");
    OK(umount2(B, MNT_DETACH), "detach");
    TEST_ASSERT(has(A "/dir/sub/deep", "deep"), "the first ones stay");

    /* The filesystem lives on in the second mount. */
    OK(mount(A "/dir", B, NULL, MS_BIND, NULL), "bind");
    OK(umount2(A, MNT_DETACH), "detach the first");
    TEST_ASSERT(has(B "/f", "changed"), "still there");
    OK(umount(B), "umount");

    /* A file on a file. */
    TEST_ASSERT(put(A "/x", "x") && put(B "/y", "y"), "create");
    FAILS(mount(A "/x", B, NULL, MS_BIND, NULL), ENOTDIR, "a file on a directory");
    OK(mount(A "/x", B "/y", NULL, MS_BIND, NULL), "bind a file");
    TEST_ASSERT(has(B "/y", "x"), "the other contents");
    FAILS(unlink(B "/y"), EBUSY, "a name with something on it");
    OK(umount(B "/y"), "umount");
    TEST_ASSERT(has(B "/y", "y"), "as before");
    OK(unlink(A "/x"), "unlink");
    OK(unlink(B "/y"), "unlink");
    OK(rmdir(A), "rmdir");
    OK(rmdir(B), "rmdir");
    return TEST_PASS;
}

static int test_mount_move(void)
{
    OK(mkdir(A, 0755), "mkdir");
    OK(mkdir(B, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    OK(mkdir(A "/sub", 0755), "mkdir");
    OK(mount("none", A "/sub", "ramfs", 0, NULL), "mount inside");
    TEST_ASSERT(put(A "/sub/f", "x"), "create");
    int fd = open(A "/sub/f", O_RDONLY);

    FAILS(mount(A, A "/sub", NULL, MS_MOVE, NULL), ELOOP, "into itself");
    FAILS(mount(A "/sub/f", B, NULL, MS_MOVE, NULL), ENOTDIR, "a file to a directory");
    FAILS(mount("/etc", B, NULL, MS_MOVE, NULL), EINVAL, "not a mount");
    OK(mount(A, B, NULL, MS_MOVE, NULL), "move, with an open file");
    TEST_ASSERT(has(B "/sub/f", "x") && !exists(A "/sub"), "all of it has moved");
    close(fd);
    OK(umount(B "/sub"), "umount");
    OK(umount(B), "umount");
    OK(rmdir(A), "rmdir");
    OK(rmdir(B), "rmdir");
    return TEST_PASS;
}

static int test_mount_read_only(void)
{
    struct statfs st;
    int fd;

    OK(mkdir(A, 0755), "mkdir");
    OK(mkdir(B, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    TEST_ASSERT(put(A "/f", "x"), "create");

    /* One place read-only and the other not. */
    OK(mount(A, B, NULL, MS_BIND, NULL), "bind");
    OK(mount(NULL, B, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL), "only this place");
    FAILS(open(B "/f", O_WRONLY), EROFS, "open for writing");
    FAILS(open(B "/new", O_WRONLY | O_CREAT, 0644), EROFS, "create");
    FAILS(mkdir(B "/d", 0755), EROFS, "mkdir");
    FAILS(unlink(B "/f"), EROFS, "unlink");
    FAILS(chmod(B "/f", 0600), EROFS, "chmod");
    FAILS(truncate(B "/f", 0), EROFS, "truncate");
    FAILS(access(B "/f", W_OK), EROFS, "access");
    OK(access(B "/f", R_OK), "reading is fine");
    OK(statfs(B, &st), "statfs");
    TEST_ASSERT(st.f_flags & ST_RDONLY, "statfs says so");
    OK(statfs(A, &st), "statfs");
    TEST_ASSERT(!(st.f_flags & ST_RDONLY), "but not of the other");
    TEST_ASSERT(put(A "/f", "y"), "which can be written");
    OK(umount(B), "umount");

    /* All of the filesystem, which has to wait for writers. */
    fd = open(A "/f", O_WRONLY);
    FAILS(mount(NULL, A, NULL, MS_REMOUNT | MS_RDONLY, NULL), EBUSY, "a writer");
    close(fd);
    fd = open(A "/f", O_RDONLY);
    OK(mount(NULL, A, NULL, MS_REMOUNT | MS_RDONLY, NULL), "a reader is fine");
    FAILS(fchmod(fd, 0600), EROFS, "through a descriptor");
    close(fd);
    FAILS(unlink(A "/f"), EROFS, "unlink");
    OK(mount(NULL, A, NULL, MS_REMOUNT, NULL), "and back");
    OK(unlink(A "/f"), "unlink");
    OK(umount(A), "umount");
    OK(rmdir(A), "rmdir");
    OK(rmdir(B), "rmdir");
    return TEST_PASS;
}

static int run(const char *path)
{
    char *argv[] = { (char *)path, NULL };
    int status = -1;
    pid_t pid = fork();

    if (pid == 0) {
        execve(path, argv, argv + 1);
        _exit(errno);
    }
    return waitpid(pid, &status, 0) == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int test_mount_flags(void)
{
    struct statfs st;
    int fd;

    if (!exists("/bin/true"))
        return TEST_SKIP;
    OK(mkdir(A, 0755), "mkdir");
    OK(mkdir(B, 0755), "mkdir");
    OK(mount("/bin", A, NULL, MS_BIND, NULL), "bind");
    TEST_ASSERT_EQ(run(A "/true"), 0, "run a program");
    OK(mount(NULL, A, NULL, MS_REMOUNT | MS_BIND | MS_NOEXEC | MS_NOSUID, NULL), "noexec");
    TEST_ASSERT_EQ(run(A "/true"), EACCES, "now it does not run");
    OK(statfs(A, &st), "statfs");
    TEST_ASSERT_EQ((int)(st.f_flags & (ST_NOEXEC | ST_NOSUID | ST_NODEV)),
                   ST_NOEXEC | ST_NOSUID, "the flags");
    OK(umount(A), "umount");

    OK(mount("dev", B, "devfs", MS_NODEV, NULL), "the devices a second time");
    FAILS(open(B "/null", O_RDWR), EACCES, "nodev");
    OK(umount(B), "umount");
    fd = open("/dev/null", O_RDWR);
    TEST_ASSERT(fd >= 0, "the first place stays as it is");
    close(fd);
    OK(rmdir(A), "rmdir");
    OK(rmdir(B), "rmdir");
    return TEST_PASS;
}

/* ----------------------------------------------------------- block devices -- */

/* The path of the disk that the root is on, or "". */
static const char *root_disk(void)
{
    static char path[64];
    struct stat root, st;
    struct dirent *e;
    DIR *dir = opendir("/dev");

    path[0] = '\0';
    if (!dir || stat("/", &root) < 0)
        return path;
    while ((e = readdir(dir))) {
        snprintf(path, sizeof(path), "/dev/%s", e->d_name);
        if (stat(path, &st) == 0 && S_ISBLK(st.st_mode) && st.st_rdev == root.st_dev)
            break;
        path[0] = '\0';
    }
    closedir(dir);
    return path;
}

static int test_block_device(void)
{
    static unsigned char whole[2048], part[700];
    const char *disk = root_disk();
    uint64_t bytes = 0;
    int fd, sector = 0;

    if (!*disk)
        return TEST_SKIP;       /* the root is not on a disk */
    FAILS(open(disk, O_RDWR), EBUSY, "writing to a mounted disk");
    fd = open(disk, O_RDONLY);
    TEST_ASSERT(fd >= 0, "reading it");
    OK(ioctl(fd, BLKGETSIZE64, &bytes), "its size");
    OK(ioctl(fd, BLKSSZGET, &sector), "its sectors");
    TEST_ASSERT_EQ(sector, 512, "the usual size");
    TEST_ASSERT(bytes && lseek(fd, 0, SEEK_END) == (off_t)bytes, "seek to the end");
    TEST_ASSERT_EQ((int)read(fd, part, sizeof(part)), 0, "the end of the disk");
    TEST_ASSERT_EQ((int)pread(fd, whole, sizeof(whole), 0), (int)sizeof(whole), "pread");
    TEST_ASSERT_EQ((int)pread(fd, part, sizeof(part), 777), (int)sizeof(part), "unaligned");
    TEST_ASSERT(!memcmp(part, whole + 777, sizeof(part)), "the same bytes");
    OK(fsync(fd), "fsync");
    OK(close(fd), "close");
    return TEST_PASS;
}

/* The same disk twice is one filesystem. */
static int test_mount_disk_again(void)
{
    const char *disk = root_disk();
    struct stat here, there;
    struct statfs st;
    const char *type;

    if (!*disk)
        return TEST_SKIP;
    OK(statfs("/", &st), "statfs");
    type = st.f_type == 0xEF53 ? "ext4" : "frfs";
    OK(mkdir(A, 0755), "mkdir");
    FAILS(mount(disk, A, type, MS_RDONLY, NULL), EBUSY, "read-only, but it is not");
    FAILS(mount(disk, A, st.f_type == 0xEF53 ? "frfs" : "ext4", 0, NULL), EBUSY,
          "as another type");
    OK(mount(disk, A, type, 0, NULL), "mount");
    TEST_ASSERT(put("/mount_again", "x") && has(A "/mount_again", "x"), "one filesystem");
    OK(stat("/mount_again", &here), "stat");
    OK(stat(A "/mount_again", &there), "stat");
    TEST_ASSERT(here.st_ino == there.st_ino && here.st_dev == there.st_dev, "one file");
    OK(unlink(A "/mount_again"), "unlink");
    TEST_ASSERT(!exists("/mount_again"), "it is gone in both");
    OK(umount(A), "umount");
    OK(rmdir(A), "rmdir");
    return TEST_PASS;
}

static int test_statfs(void)
{
    struct statfs st, other;
    struct statvfs vst;
    int fd;

    OK(statfs("/", &st), "statfs");
    OK(statvfs("/", &vst), "statvfs");
    TEST_ASSERT(st.f_blocks > 0 && st.f_bfree <= st.f_blocks &&
                st.f_bavail <= st.f_bfree, "blocks");
    TEST_ASSERT(vst.f_blocks == st.f_blocks && vst.f_frsize == (unsigned long)st.f_frsize,
                "both say the same");
    TEST_ASSERT_EQ((int)st.f_namelen, 255, "length of a name");
    fd = open("/", O_RDONLY | O_DIRECTORY);
    OK(fstatfs(fd, &other), "fstatfs");
    close(fd);
    TEST_ASSERT(other.f_type == st.f_type && other.f_fsid[0] == st.f_fsid[0], "the same");
    OK(statfs("/tmp", &other), "statfs");
    TEST_ASSERT(other.f_fsid[0] != st.f_fsid[0], "another filesystem");
    FAILS(statfs("/no", &st), ENOENT, "no such file");
    FAILS(statfs("/", (void *)16), EFAULT, "a bad pointer");
    return TEST_PASS;
}

/* ------------------------------------------------------------------- paths -- */

/* Paths can be as long as PATH_MAX says, and longer ones have an error of their own. */
static int test_long_paths(void)
{
    static char path[5000], cwd[5000];
    size_t at;

    OK(mkdir(A, 0755), "mkdir");
    OK(mount("none", A, "ramfs", 0, NULL), "mount");
    strcpy(path, A);
    for (at = strlen(path); at < 1900; at = strlen(path)) {
        path[at] = '/';
        memset(path + at + 1, 'd', 200);
        path[at + 201] = '\0';
        OK(mkdir(path, 0755), "mkdir of a long path");
    }
    OK(chdir(path), "chdir");
    TEST_ASSERT(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, path), "getcwd");
    FAILS(getcwd(cwd, 100) ? 0 : -1, ERANGE, "a short buffer");
    OK(chdir("/"), "chdir");
    strcat(path, "/f");
    TEST_ASSERT(put(path, "x") && has(path, "x"), "a file");
    memset(path, '/', sizeof(path) - 1);
    path[4095] = '\0';
    OK(access(path, F_OK), "4095 bytes");
    path[4095] = '/';
    FAILS(access(path, F_OK), ENAMETOOLONG, "4096 bytes");
    OK(umount(A), "umount frees all of them");
    OK(rmdir(A), "rmdir");
    return TEST_PASS;
}

/* An absolute path does not need the descriptor. */
static int test_absolute_at(void)
{
    struct stat st;

    OK(fstatat(-5, "/tmp", &st, 0), "an absolute path");
    FAILS(fstatat(-5, "tmp", &st, 0), EBADF, "a relative one");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "mount_basic", test_mount_basic, false },
    { "mount_errors", test_mount_errors, false },
    { "mount_busy", test_mount_busy, false },
    { "mount_stack", test_mount_stack, false },
    { "mount_bind", test_mount_bind, false },
    { "mount_move", test_mount_move, false },
    { "mount_read_only", test_mount_read_only, false },
    { "mount_flags", test_mount_flags, false },
    { "block_device", test_block_device, false },
    { "mount_disk_again", test_mount_disk_again, false },
    { "statfs", test_statfs, false },
    { "long_paths", test_long_paths, false },
    { "absolute_at", test_absolute_at, false },
};

struct test_suite test_mount = {
    .name = "Mounts",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
