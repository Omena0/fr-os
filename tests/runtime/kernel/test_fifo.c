/*
 * test_fifo.c - pipes with a name, device nodes, and opening a pipe again by descriptor.
 */
#include "test_framework.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* One in memory and one on the disk. */
static const char *const places[] = { "/tmp/fifo", "/root/fifo" };

#define PLACES (sizeof(places) / sizeof(places[0]))

static void short_sleep(void)
{
    const struct timespec nap = { 0, 30000000 };

    nanosleep(&nap, NULL);
}

/* The root filesystem can be FrFS, which has no special files. */
static size_t count_places(void)
{
    unlink(places[1]);
    if (mkfifo(places[1], 0600) < 0 && errno == EPERM)
        return 1;
    unlink(places[1]);
    return PLACES;
}

static int type_in_directory(const char *dir, const char *name)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int type = -1;

    while (d && (e = readdir(d)) != NULL)
        if (!strcmp(e->d_name, name))
            type = e->d_type;
    if (d)
        closedir(d);
    return type;
}

static int test_make(void)
{
    size_t count = count_places();
    mode_t mask = umask(022);
    struct stat st;

    for (size_t i = 0; i < count; i++) {
        unlink(places[i]);
        TEST_ASSERT_EQ(mkfifo(places[i], 0666), 0, "mkfifo");
        TEST_ASSERT_EQ(stat(places[i], &st), 0, "it is there");
        TEST_ASSERT_EQ(st.st_mode, S_IFIFO | 0644, "with the type, and the umask applied");
        TEST_ASSERT_EQ(st.st_size, 0, "and nothing in it");
        TEST_ASSERT_EQ(mkfifo(places[i], 0666), -1, "not twice");
        TEST_ASSERT_EQ(errno, EEXIST, "because it exists");
        TEST_ASSERT_EQ(type_in_directory(i ? "/root" : "/tmp", "fifo"), DT_FIFO,
                       "readdir knows the type");
        TEST_ASSERT_EQ(truncate(places[i], 0), -1, "there is nothing to cut off");
        TEST_ASSERT_EQ(unlink(places[i]), 0, "unlink");
    }
    umask(mask);
    TEST_ASSERT_EQ(mknod("/tmp/fifo", S_IFDIR | 0755, 0), -1, "not a directory");
    TEST_ASSERT_EQ(errno, EPERM, "which needs mkdir");
    TEST_ASSERT_EQ(mknod("/tmp/fifo", S_IFLNK | 0755, 0), -1, "and not a link");
    TEST_ASSERT_EQ(errno, EINVAL, "which needs symlink");
    TEST_ASSERT_EQ(mknod("/tmp/fifo", 0600, 0), 0, "without a type, a regular file");
    TEST_ASSERT_EQ(stat("/tmp/fifo", &st), 0, "which is there");
    TEST_ASSERT(S_ISREG(st.st_mode), "and regular");
    unlink("/tmp/fifo");
    return TEST_PASS;
}

/* Either side waits for the other, whoever comes first. */
static int test_rendezvous(void)
{
    size_t count = count_places();
    for (size_t i = 0; i < count * 2; i++) {
        const char *path = places[i / 2];
        bool reader_first = i % 2;
        int fd, status;
        char text[8];
        pid_t pid;

        mkfifo(path, 0600);
        pid = fork();
        if (pid == 0) {
            if (reader_first)
                short_sleep();
            fd = open(path, O_WRONLY);
            _exit(fd >= 0 && write(fd, "hello", 5) == 5 ? 0 : 1);
        }
        if (!reader_first)
            short_sleep();
        fd = open(path, O_RDONLY);
        TEST_ASSERT(fd >= 0, "open for reading");
        TEST_ASSERT_EQ(read(fd, text, sizeof(text)), 5, "what the other side has written");
        TEST_ASSERT_EQ(memcmp(text, "hello", 5), 0, "is what comes");
        TEST_ASSERT_EQ(read(fd, text, sizeof(text)), 0, "and then the end");
        waitpid(pid, &status, 0);
        TEST_ASSERT_EQ(status, 0, "the writer has succeeded");
        close(fd);
        unlink(path);
    }
    return TEST_PASS;
}

static void ignore(int sig)
{
    (void)sig;
}

/* A signal ends the waiting, and nothing of the attempt stays. */
static int test_interrupted_open(void)
{
    struct sigaction action = { .sa_handler = ignore };
    int status;
    pid_t pid;

    mkfifo("/tmp/fifo", 0600);
    pid = fork();
    if (pid == 0) {
        sigaction(SIGUSR1, &action, NULL);
        _exit(open("/tmp/fifo", O_RDONLY) == -1 && errno == EINTR ? 0 : 1);
    }
    short_sleep();
    kill(pid, SIGUSR1);
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "the open fails with EINTR");
    TEST_ASSERT_EQ(open("/tmp/fifo", O_WRONLY | O_NONBLOCK), -1, "nobody reads any more");
    TEST_ASSERT_EQ(errno, ENXIO, "and a writer hears that");
    unlink("/tmp/fifo");
    return TEST_PASS;
}

static int test_nonblocking(void)
{
    struct pollfd p = { .events = POLLIN };
    int in, out;
    char c;

    mkfifo("/tmp/fifo", 0600);
    in = open("/tmp/fifo", O_RDONLY | O_NONBLOCK);
    TEST_ASSERT(in >= 0, "a reader need not wait");
    p.fd = in;
    TEST_ASSERT_EQ(poll(&p, 1, 0), 0, "nobody has hung up if nobody has come");
    TEST_ASSERT_EQ(read(in, &c, 1), 0, "but there is nothing to read");

    out = open("/tmp/fifo", O_WRONLY | O_NONBLOCK);
    TEST_ASSERT(out >= 0, "with a reader, there can be a writer");
    TEST_ASSERT_EQ(read(in, &c, 1), -1, "and something may come");
    TEST_ASSERT_EQ(errno, EAGAIN, "later");
    TEST_ASSERT_EQ(write(out, "x", 1), 1, "write");
    TEST_ASSERT_EQ(poll(&p, 1, 0), 1, "it can be read");
    TEST_ASSERT_EQ(p.revents, POLLIN, "and nothing else");
    TEST_ASSERT_EQ(read(in, &c, 1), 1, "read");
    close(out);
    TEST_ASSERT_EQ(poll(&p, 1, 0), 1, "the writer has gone");
    TEST_ASSERT_EQ(p.revents, POLLHUP, "which is a hangup");
    close(in);

    /* One descriptor for both sides waits for nobody. */
    in = open("/tmp/fifo", O_RDWR);
    TEST_ASSERT(in >= 0, "open for both");
    TEST_ASSERT_EQ(write(in, "y", 1), 1, "write");
    TEST_ASSERT_EQ(read(in, &c, 1), 1, "and read it back");
    TEST_ASSERT_EQ(c, 'y', "as it was");
    close(in);

    /* What nobody has read is gone with the last descriptor. */
    in = open("/tmp/fifo", O_RDWR | O_NONBLOCK);
    TEST_ASSERT_EQ(write(in, "z", 1), 1, "write");
    close(in);
    in = open("/tmp/fifo", O_RDWR | O_NONBLOCK);
    TEST_ASSERT_EQ(read(in, &c, 1), -1, "it is empty again");
    close(in);
    unlink("/tmp/fifo");
    return TEST_PASS;
}

/* A pipe without a name can be opened by descriptor, also when the writer has gone. */
static int test_open_by_descriptor(void)
{
    char path[32], link[64];
    struct stat a, b;
    int fds[2], again;
    ssize_t n;
    char c;

    TEST_ASSERT_EQ(pipe(fds), 0, "pipe");
    snprintf(path, sizeof(path), "/dev/fd/%d", fds[0]);
    n = readlink(path, link, sizeof(link) - 1);
    TEST_ASSERT(n > 0, "the link");
    link[n] = '\0';
    TEST_ASSERT_EQ(strncmp(link, "pipe:[", 6), 0, "says that it is a pipe");
    write(fds[1], "ab", 2);
    close(fds[1]);
    again = open(path, O_RDONLY);
    TEST_ASSERT(again >= 0, "open it once more");
    TEST_ASSERT_EQ(fstat(fds[0], &a), 0, "stat");
    TEST_ASSERT_EQ(fstat(again, &b), 0, "both");
    TEST_ASSERT_EQ(a.st_ino, b.st_ino, "it is the same pipe");
    TEST_ASSERT_EQ(read(again, &c, 1), 1, "read by one");
    TEST_ASSERT_EQ(c, 'a', "the first");
    TEST_ASSERT_EQ(read(fds[0], &c, 1), 1, "and by the other");
    TEST_ASSERT_EQ(c, 'b', "the second");
    TEST_ASSERT_EQ(read(again, &c, 1), 0, "and then the end");
    close(again);
    close(fds[0]);
    return TEST_PASS;
}

/* A node is another name for the device that has its number. */
static int test_device_nodes(void)
{
    size_t count = count_places();
    struct stat st;
    int fd, status;
    char c = 'x';
    pid_t pid;

    for (size_t i = 0; i < count; i++) {
        unlink(places[i]);
        TEST_ASSERT_EQ(mknod(places[i], S_IFCHR | 0666, makedev(1, 5)), 0, "mknod");
        TEST_ASSERT_EQ(stat(places[i], &st), 0, "stat");
        TEST_ASSERT(S_ISCHR(st.st_mode), "it is a device");
        TEST_ASSERT_EQ(st.st_rdev, makedev(1, 5), "with this number");
        fd = open(places[i], O_RDONLY);
        TEST_ASSERT(fd >= 0, "open");
        TEST_ASSERT_EQ(read(fd, &c, 1), 1, "read");
        TEST_ASSERT_EQ(c, 0, "from /dev/zero");
        close(fd);
        unlink(places[i]);

        TEST_ASSERT_EQ(mknod(places[i], S_IFBLK | 0600, makedev(1000, 7)), 0,
                       "a number that no device has");
        TEST_ASSERT_EQ(stat(places[i], &st), 0, "stat");
        TEST_ASSERT_EQ(st.st_rdev, makedev(1000, 7), "is kept");
        TEST_ASSERT_EQ(open(places[i], O_RDONLY), -1, "but cannot be opened");
        TEST_ASSERT_EQ(errno, ENXIO, "as there is no such device");
        unlink(places[i]);
    }
    pid = fork();
    if (pid == 0) {
        setuid(1000);
        if (mknod("/tmp/fifo", S_IFCHR | 0666, makedev(1, 5)) == 0 || errno != EPERM)
            _exit(1);
        _exit(mkfifo("/tmp/fifo", 0600) == 0 && unlink("/tmp/fifo") == 0 ? 0 : 2);
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "a user can make pipes, and no devices");
    return TEST_PASS;
}

static struct test_case fifo_cases[] = {
    { "fifo_make", test_make, false },
    { "fifo_rendezvous", test_rendezvous, false },
    { "fifo_interrupted_open", test_interrupted_open, false },
    { "fifo_nonblocking", test_nonblocking, false },
    { "pipe_open_by_descriptor", test_open_by_descriptor, false },
    { "device_nodes", test_device_nodes, false },
};

struct test_suite test_fifo = {
    .name = "Named pipes",
    .cases = fifo_cases,
    .num_cases = sizeof(fifo_cases) / sizeof(fifo_cases[0]),
};
