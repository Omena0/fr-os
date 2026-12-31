/*
 * test_pty.c - pseudo-terminals, what the line discipline does to output and echo,
 * and sessions on a terminal of their own.
 *
 * Most cases use one pair: the test writes to the master what a user would type,
 * and reads there what would be on the screen.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <uapi/device.h>

static int master, slave;
static char buf[256];

static void pause_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&ts, NULL);
}

static long get(int fd)
{
    memset(buf, 0, sizeof(buf));
    return read(fd, buf, sizeof(buf) - 1);
}

static long put(int fd, const char *text)
{
    return write(fd, text, strlen(text));
}

/* What the terminal shows after `text` was typed. */
static const char *echo_of(const char *text)
{
    struct pollfd p = { .fd = master, .events = POLLIN };

    put(master, text);
    memset(buf, 0, sizeof(buf));
    if (poll(&p, 1, 0) == 1)
        get(master);
    return buf;
}

static void set_flags(unsigned iflag, unsigned oflag, unsigned lflag)
{
    struct termios t;

    tcgetattr(slave, &t);
    t.c_iflag = iflag;
    t.c_oflag = oflag;
    t.c_lflag = lflag;
    tcsetattr(slave, TCSAFLUSH, &t);
}

static bool readable(int fd)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };

    return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}

static int before(void)
{
    return openpty(&master, &slave, NULL, NULL, NULL);
}

static void after(void)
{
    close(slave);
    close(master);
}

/* Run the body of a case with a fresh pair. */
#define WITH_PTY(name)                                                         \
    static int name##_body(void);                                              \
    static int name(void)                                                      \
    {                                                                          \
        int result;                                                            \
                                                                               \
        TEST_ASSERT_EQ(before(), 0, "openpty");                                \
        result = name##_body();                                                \
        after();                                                               \
        return result;                                                         \
    }                                                                          \
    static int name##_body(void)

static int test_names(void)
{
    char name[32], from_slave[32];
    struct stat by_name, by_fd;
    int m, s;

    m = posix_openpt(O_RDWR | O_NOCTTY);
    TEST_ASSERT_GE(m, 0, "posix_openpt");
    TEST_ASSERT_EQ(ptsname_r(m, name, sizeof(name)), 0, "ptsname_r");
    TEST_ASSERT_EQ(open(name, O_RDWR | O_NOCTTY), -1, "the slave is locked");
    TEST_ASSERT_EQ(errno, EIO, "which is EIO");
    TEST_ASSERT_EQ(grantpt(m), 0, "grantpt");
    TEST_ASSERT_EQ(unlockpt(m), 0, "unlockpt");
    s = open(name, O_RDWR | O_NOCTTY);
    TEST_ASSERT_GE(s, 0, "open the slave");
    TEST_ASSERT(isatty(s) && isatty(m), "both are terminals");
    TEST_ASSERT_EQ(ttyname_r(s, from_slave, sizeof(from_slave)), 0, "ttyname_r");
    TEST_ASSERT_STR_EQ(from_slave, name, "gives the same name");
    TEST_ASSERT_EQ(stat(name, &by_name), 0, "stat by name");
    TEST_ASSERT_EQ(fstat(s, &by_fd), 0, "and by descriptor");
    TEST_ASSERT(S_ISCHR(by_name.st_mode) && S_ISCHR(by_fd.st_mode), "a device");
    TEST_ASSERT_EQ(by_name.st_rdev, by_fd.st_rdev, "with the same number");

    close(m);
    TEST_ASSERT_EQ(stat(name, &by_name), -1, "the name goes with the master");
    close(s);
    TEST_ASSERT_EQ(grantpt(0), -1, "the console is not a master");
    return TEST_PASS;
}

static int test_many(void)
{
    int m[70], count = 0;
    int again;

    while (count < 70 && (m[count] = posix_openpt(O_RDWR)) >= 0)
        count++;
    again = errno;
    for (int i = 0; i < count; i++)
        close(m[i]);
    TEST_ASSERT(count >= 32, "many pairs can exist");
    TEST_ASSERT(again == ENOSPC || again == EMFILE, "up to a limit");
    m[0] = posix_openpt(O_RDWR);
    TEST_ASSERT_GE(m[0], 0, "closing them makes room");
    close(m[0]);
    return TEST_PASS;
}

WITH_PTY(test_both_ways)
{
    TEST_ASSERT_EQ(put(master, "hi\n"), 3, "type a line");
    TEST_ASSERT_EQ(get(slave), 3, "the program reads it");
    TEST_ASSERT_STR_EQ(buf, "hi\n", "as it was");
    get(master);
    TEST_ASSERT_STR_EQ(buf, "hi\r\n", "and it was echoed");
    TEST_ASSERT_EQ(put(slave, "a\nb"), 3, "the program writes");
    get(master);
    TEST_ASSERT_STR_EQ(buf, "a\r\nb", "with newlines mapped");
    return TEST_PASS;
}

WITH_PTY(test_output_flags)
{
    static const struct {
        unsigned oflag;
        const char *text, *shown;
    } cases[] = {
        { ONLCR, "a\n\tb", "a\n\tb" },                      /* no OPOST */
        { OPOST, "a\nb\r\n", "a\nb\r\n" },
        { OPOST | ONLCR, "a\n", "a\r\n" },
        { OPOST | OCRNL, "a\r", "a\n" },
        { OPOST | ONOCR, "\ra\r\r", "a\r" },
        { OPOST | ONLCR | TAB3, "ab\tc\n\td", "ab      c\r\n        d" },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        /* Start in column 0, whatever the last case did. */
        set_flags(0, OPOST | ONLCR, 0);
        put(slave, "\n");
        get(master);
        set_flags(0, cases[i].oflag, 0);
        put(slave, cases[i].text);
        get(master);
        TEST_ASSERT_STR_EQ(buf, cases[i].shown, "output is processed");
    }
    return TEST_PASS;
}

WITH_PTY(test_echo)
{
    const unsigned edit = ICANON | IEXTEN | ECHO | ECHOE | ECHOK;

    set_flags(IUTF8, 0, edit | ECHOCTL | ECHOKE);
    TEST_ASSERT_STR_EQ(echo_of("ab"), "ab", "echo comes before the line ends");
    TEST_ASSERT_STR_EQ(echo_of("\x7f"), "\b \b", "erase");
    TEST_ASSERT_STR_EQ(echo_of("\x01"), "^A", "a control character");
    TEST_ASSERT_STR_EQ(echo_of("\x7f"), "\b \b\b \b", "has two columns to erase");
    TEST_ASSERT_STR_EQ(echo_of("\xc3\xa4"), "\xc3\xa4", "UTF-8");
    TEST_ASSERT_STR_EQ(echo_of("\x7f"), "\b \b", "has one");
    TEST_ASSERT_STR_EQ(echo_of("bc\x15"), "bc\b \b\b \b\b \b", "kill");
    TEST_ASSERT_STR_EQ(echo_of("\x7f"), "", "there is nothing left to erase");
    echo_of("xy");
    TEST_ASSERT_STR_EQ(echo_of("\x12"), "^R\nxy", "reprint");
    echo_of("\n");

    set_flags(0, OPOST | ONLCR, edit);
    echo_of("\n");
    echo_of("ab\t");
    TEST_ASSERT_STR_EQ(echo_of("\x7f"), "\b \b\b \b\b \b\b \b\b \b\b \b",
                       "a tab goes back to where it began");
    TEST_ASSERT_STR_EQ(echo_of("\x15"), "\x15\r\n", "kill without ECHOKE");

    set_flags(0, 0, ICANON);
    TEST_ASSERT_STR_EQ(echo_of("ab\n"), "", "no echo");
    set_flags(0, 0, ICANON | ECHONL);
    TEST_ASSERT_STR_EQ(echo_of("ab\n"), "\n", "only the newline");
    set_flags(0, 0, ECHO);
    TEST_ASSERT_STR_EQ(echo_of("a\r"), "a\r", "echo in raw mode");
    return TEST_PASS;
}

/* Each side waits for the other when a buffer is full, and nothing is lost. */
WITH_PTY(test_flow)
{
    enum { TOTAL = 40000 };
    long got = 0;
    bool right = true;
    int status;
    int pid;

    for (int way = 0; way < 2; way++) {
        int from = way ? slave : master, to = way ? master : slave;

        set_flags(0, 0, 0);
        pid = fork();
        if (pid == 0) {
            char block[100];

            for (int i = 0; i < TOTAL / 100; i++) {
                memset(block, 'a' + i % 26, sizeof(block));
                for (int sent = 0; sent < 100;) {
                    long n = write(to, block + sent, (size_t)(100 - sent));

                    if (n <= 0)
                        _exit(1);
                    sent += (int)n;
                }
            }
            _exit(0);
        }
        for (got = 0; got < TOTAL;) {
            long n = get(from);

            if (n <= 0)
                break;
            for (long i = 0; i < n; i++)
                right &= buf[i] == 'a' + (got + i) / 100 % 26;
            got += n;
        }
        waitpid(pid, &status, 0);
        TEST_ASSERT_EQ(got, TOTAL, "everything arrives");
        TEST_ASSERT(right, "in order");
        TEST_ASSERT_EQ(status, 0, "and the writer is done");
    }
    return TEST_PASS;
}

WITH_PTY(test_nonblocking)
{
    static char block[1000];
    long total = 0, n;

    set_flags(0, 0, 0);
    fcntl(master, F_SETFL, O_RDWR | O_NONBLOCK);
    TEST_ASSERT_EQ(get(master), -1, "nothing to read");
    TEST_ASSERT_EQ(errno, EAGAIN, "is EAGAIN");
    while ((n = write(master, block, sizeof(block))) > 0)
        total += n;
    TEST_ASSERT_EQ(errno, EAGAIN, "a full buffer too");
    TEST_ASSERT_EQ(total, 4096, "after what fits");
    TEST_ASSERT_EQ(get(slave), 255, "read some");
    TEST_ASSERT_EQ(write(master, block, sizeof(block)), 255, "and it fits again");
    return TEST_PASS;
}

WITH_PTY(test_poll)
{
    struct pollfd p = { .fd = master, .events = POLLIN | POLLOUT };

    TEST_ASSERT_EQ(poll(&p, 1, 0), 1, "the master can be written");
    TEST_ASSERT_EQ(p.revents, POLLOUT, "and not read");
    put(slave, "x");
    poll(&p, 1, 0);
    TEST_ASSERT_EQ(p.revents, POLLIN | POLLOUT, "until there is output");
    TEST_ASSERT(!readable(slave), "which is not input");
    get(master);
    close(slave);
    p.events = POLLIN;
    TEST_ASSERT_EQ(poll(&p, 1, 0), 1, "closing the slave");
    TEST_ASSERT_EQ(p.revents, POLLHUP, "hangs up");
    return TEST_PASS;
}

static int test_slave_closes(void)
{
    char name[32];

    TEST_ASSERT_EQ(before(), 0, "openpty");
    ptsname_r(master, name, sizeof(name));
    put(slave, "last");
    close(slave);
    TEST_ASSERT_EQ(get(master), 4, "output stays after the slave is closed");
    TEST_ASSERT_EQ(get(master), -1, "then there is no more");
    TEST_ASSERT_EQ(errno, EIO, "which is EIO");
    slave = open(name, O_RDWR | O_NOCTTY);
    TEST_ASSERT_GE(slave, 0, "it can be opened again");
    put(slave, "new");
    TEST_ASSERT_EQ(get(master), 3, "and works");
    after();
    return TEST_PASS;
}

static int test_master_closes(void)
{
    int status;
    int pid;

    TEST_ASSERT_EQ(before(), 0, "openpty");
    pid = fork();
    if (pid == 0) {
        close(master);
        _exit(get(slave) == 0 ? 0 : 1);
    }
    pause_ms(30);
    close(master);
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "a waiting read ends with end of file");
    TEST_ASSERT_EQ(put(slave, "x"), -1, "a write fails");
    TEST_ASSERT_EQ(errno, EIO, "with EIO");
    TEST_ASSERT(!isatty(slave), "and there is no terminal");
    close(slave);
    return TEST_PASS;
}

/* A program on a terminal of its own, as a terminal emulator starts one. */
static int test_forkpty(void)
{
    struct winsize size = { .ws_row = 10, .ws_col = 40 };
    int status, m;
    int pid = forkpty(&m, NULL, NULL, &size);

    if (pid == 0) {
        struct winsize ws;
        int fd = open("/dev/tty", O_RDWR);

        if (fd < 0 || getpgrp() != getpid() || tcgetsid(0) != getpid() ||
            tcgetpgrp(0) != getpid())
            _exit(1);
        if (ioctl(fd, TIOCGWINSZ, &ws) < 0 || ws.ws_col != 40)
            _exit(2);
        put(1, "ready\n");
        if (get(0) != 3)
            _exit(3);
        _exit(7);
    }
    TEST_ASSERT(pid > 0, "forkpty");
    get(m);
    TEST_ASSERT_STR_EQ(buf, "ready\r\n", "its output arrives");
    put(m, "go\n");
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFEXITED(status), "it ends by itself");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 7, "and had its own terminal");
    close(m);

    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0)
        for (;;)
            pause();
    pause_ms(30);
    put(m, "\x03");
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "^C reaches it");
    close(m);
    return TEST_PASS;
}

static int test_hangup(void)
{
    int status, m;
    int pid = forkpty(&m, NULL, NULL, NULL);

    if (pid == 0)
        for (;;)
            pause();
    pause_ms(30);
    close(m);
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGHUP,
                "closing the master sends SIGHUP");
    return TEST_PASS;
}

/* The leader of a session ends. Its foreground job gets SIGHUP, and so does a stopped
 * one that it leaves behind; one that runs in the background goes on. */
static int test_leader_exits(void)
{
    int report[2];
    int status, m;
    int pid;
    char got[8] = "";
    long n = 0;

    TEST_ASSERT_EQ(pipe(report), 0, "pipe");
    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) {
        static const char kinds[] = "fsb";      /* foreground, stopped, background */
        int jobs[3];

        signal(SIGTTOU, SIG_IGN);
        for (int i = 0; i < 3; i++) {
            jobs[i] = fork();
            if (jobs[i] == 0) {
                sigset_t set;
                int sig = 0;

                sigemptyset(&set);
                sigaddset(&set, SIGHUP);
                sigaddset(&set, SIGALRM);
                sigprocmask(SIG_BLOCK, &set, NULL);
                setpgid(0, 0);
                if (i == 1)
                    raise(SIGSTOP);
                alarm(1);
                sigwait(&set, &sig);
                if (sig == SIGHUP)
                    write(report[1], &kinds[i], 1);
                _exit(0);
            }
            setpgid(jobs[i], jobs[i]);
        }
        tcsetpgrp(0, jobs[0]);
        waitpid(jobs[1], NULL, WUNTRACED);
        pause_ms(30);
        _exit(0);
    }
    close(report[1]);
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "the leader ends");
    while (n < 7) {
        long more = read(report[0], got + n, 1);

        if (more <= 0)
            break;
        n += more;
    }
    close(report[0]);
    close(m);
    TEST_ASSERT_EQ(n, 2, "two jobs hear of it");
    TEST_ASSERT(strchr(got, 'f') && strchr(got, 's'),
                "the foreground one and the stopped one");
    return TEST_PASS;
}

static int test_devices(void)
{
    int null = open("/dev/null", O_RDWR | O_CREAT | O_TRUNC, 0666);
    int zero = open("/dev/zero", O_RDONLY);
    int full = open("/dev/full", O_WRONLY);
    struct stat st;

    TEST_ASSERT(null >= 0 && zero >= 0 && full >= 0, "they can be opened");
    TEST_ASSERT_EQ(put(null, "gone"), 4, "null takes everything");
    TEST_ASSERT_EQ(get(null), 0, "and gives nothing");
    memset(buf, 1, sizeof(buf));
    TEST_ASSERT_EQ(read(zero, buf, 9), 9, "zero gives");
    TEST_ASSERT(buf[0] == 0 && buf[8] == 0 && buf[9] == 1, "zeros");
    TEST_ASSERT_EQ(put(full, "x"), -1, "full is full");
    TEST_ASSERT_EQ(errno, ENOSPC, "ENOSPC");
    TEST_ASSERT_EQ(fstat(null, &st), 0, "fstat");
    TEST_ASSERT_EQ(st.st_rdev, DEV_NULL, "the device number");
    TEST_ASSERT_EQ(open("/dev/nothing", O_RDONLY), -1, "no such device");
    TEST_ASSERT_EQ(open("/dev/new", O_RDWR | O_CREAT, 0666), -1,
                   "files cannot be created there");
    TEST_ASSERT_EQ(unlink("/dev/null"), -1, "or removed");
    close(null);
    close(zero);
    close(full);
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "pty_names", test_names, false },
    { "pty_many", test_many, false },
    { "pty_both_ways", test_both_ways, false },
    { "pty_output_flags", test_output_flags, false },
    { "pty_echo", test_echo, false },
    { "pty_flow", test_flow, false },
    { "pty_nonblocking", test_nonblocking, false },
    { "pty_poll", test_poll, false },
    { "pty_slave_closes", test_slave_closes, false },
    { "pty_master_closes", test_master_closes, false },
    { "pty_forkpty", test_forkpty, false },
    { "pty_hangup", test_hangup, false },
    { "pty_leader_exits", test_leader_exits, false },
    { "dev_devices", test_devices, false },
};

struct test_suite test_pty = {
    .name = "Pseudo-Terminals and Devices",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
