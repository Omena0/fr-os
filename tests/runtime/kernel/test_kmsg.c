/*
 * test_kmsg.c - /dev/kmsg, the messages of the kernel.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char message[4096];

static int open_log(int flags)
{
    return open("/dev/kmsg", flags | O_CLOEXEC);
}

static ssize_t next_message(int fd)
{
    ssize_t n = read(fd, message, sizeof(message) - 1);

    message[n > 0 ? n : 0] = '\0';
    return n;
}

static void nap(void)
{
    const struct timespec time = { 0, 50000000 };

    nanosleep(&time, NULL);
}

static int test_read(void)
{
    unsigned long long number, time, last_number = 0, last_time = 0;
    int fd = open_log(O_RDONLY | O_NONBLOCK), count = 0;
    unsigned level;
    char small[4];

    TEST_ASSERT(fd >= 0, "root can open it");
    TEST_ASSERT_EQ(read(fd, small, sizeof(small)), -1, "a message is not divided");
    TEST_ASSERT_EQ(errno, EINVAL, "which is an error");
    while (next_message(fd) > 0) {
        TEST_ASSERT_EQ(sscanf(message, "%u,%llu,%llu,-;", &level, &number, &time), 3, "format");
        TEST_ASSERT(level < 8, "the level is one of syslog");
        TEST_ASSERT(!count || number == last_number + 1, "they are numbered");
        TEST_ASSERT(time >= last_time, "and in order");
        TEST_ASSERT(strstr(message, "\n SUBSYSTEM=") != NULL, "it says who wrote it");
        last_number = number;
        last_time = time;
        count++;
    }
    TEST_ASSERT_EQ(errno, EAGAIN, "behind the last one there is nothing yet");
    TEST_ASSERT(count > 20, "those of the boot are there");
    TEST_ASSERT_EQ(lseek(fd, 0, SEEK_SET), 0, "back to the oldest");
    TEST_ASSERT(next_message(fd) > 0, "which can be read again");
    TEST_ASSERT_EQ(lseek(fd, 5, SEEK_SET), -1, "there are no other places");
    close(fd);
    return TEST_PASS;
}

static int test_write(void)
{
    int fd = open_log(O_RDWR | O_NONBLOCK);

    TEST_ASSERT(fd >= 0, "open");
    TEST_ASSERT_EQ(lseek(fd, 0, SEEK_END), 0, "behind the newest");
    TEST_ASSERT_EQ(next_message(fd), -1, "nothing is there");
    TEST_ASSERT_EQ(write(fd, "<7>a\tb\\c\n", 9), 9, "write a message");
    TEST_ASSERT(next_message(fd) > 0, "and read it");
    TEST_ASSERT_EQ(strncmp(message, "7,", 2), 0, "with its level");
    TEST_ASSERT(strstr(message, ",-;a\\x09b\\x5cc\n SUBSYSTEM=user\n") != NULL, "and its text");
    TEST_ASSERT_EQ(write(fd, message, 600), -1, "one that is too long");
    TEST_ASSERT_EQ(errno, EINVAL, "is an error");
    close(fd);
    return TEST_PASS;
}

static int test_wait(void)
{
    int fd = open_log(O_RDWR), status = 0;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    pid_t pid;

    TEST_ASSERT(fd >= 0, "open");
    lseek(fd, 0, SEEK_END);
    TEST_ASSERT_EQ(poll(&p, 1, 0), 0, "nothing to read");
    for (int i = 0; i < 2; i++) {
        pid = fork();
        if (pid == 0) {
            nap();
            _exit(write(fd, "<7>wake up", 10) == 10 ? 0 : 1);
        }
        if (i == 0)
            TEST_ASSERT_EQ(poll(&p, 1, 2000), 1, "poll waits for a message");
        do
            TEST_ASSERT(next_message(fd) > 0, "and so does read");
        while (!strstr(message, "wake up"));
        waitpid(pid, &status, 0);
        TEST_ASSERT_EQ(status, 0, "it was written");
        lseek(fd, 0, SEEK_END);
    }
    close(fd);
    return TEST_PASS;
}

/* More messages than there is room for: the oldest go, and a slow reader is told. */
static int test_overflow(void)
{
    int fd = open_log(O_RDWR | O_NONBLOCK), slow = open_log(O_RDONLY | O_NONBLOCK);
    unsigned long long number, last = 0;
    static char text[500];
    int count = 0;

    TEST_ASSERT(fd >= 0 && slow >= 0, "open");
    TEST_ASSERT(next_message(slow) > 0, "read one");
    memset(text, 'x', sizeof(text));
    memcpy(text, "<7>", 3);
    for (int i = 0; i < 700; i++) {
        size_t length = 10 + (size_t)(i * 37 % 480);

        TEST_ASSERT_EQ(write(fd, text, length), (ssize_t)length, "write");
    }
    TEST_ASSERT_EQ(next_message(slow), -1, "the next one is gone");
    TEST_ASSERT_EQ(errno, EPIPE, "and the reader is told once");
    while (next_message(slow) > 0) {
        TEST_ASSERT_EQ(sscanf(message, "%*u,%llu,", &number), 1, "a whole message");
        TEST_ASSERT(!count || number == last + 1, "and none is missing after that");
        last = number;
        count++;
    }
    TEST_ASSERT_EQ(errno, EAGAIN, "up to the end");
    TEST_ASSERT(count > 200 && count < 700, "the ring is full of them");
    close(fd);
    close(slow);
    return TEST_PASS;
}

static int test_only_root(void)
{
    int status = 0;
    pid_t pid = fork();

    if (pid == 0) {
        setuid(1000);
        _exit(open_log(O_RDONLY) == -1 && errno == EACCES ? 0 : 1);
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "a user cannot read it");
    return TEST_PASS;
}

static struct test_case kmsg_cases[] = {
    { "kmsg_read", test_read, false },
    { "kmsg_write", test_write, false },
    { "kmsg_wait", test_wait, false },
    { "kmsg_overflow", test_overflow, false },
    { "kmsg_only_root", test_only_root, false },
};

struct test_suite test_kmsg = {
    .name = "Kernel messages",
    .cases = kmsg_cases,
    .num_cases = sizeof(kmsg_cases) / sizeof(kmsg_cases[0]),
};
