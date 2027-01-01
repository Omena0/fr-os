/*
 * test_tty.c - reading from the terminal: VMIN and VTIME, input mapping,
 * canonical lines and signal characters.
 *
 * TIOCSTI stands in for the keyboard. A child process types when the case is
 * about a read that is already waiting. Every case starts from raw_mode(),
 * which discards unread input, and the suite puts the terminal back afterwards.
 */
#include "test_framework.h"
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

#define TTY       0
#define MS        1000000L
#define DECISEC   100   /* one VTIME unit, in ms */
#define SLACK     20    /* two scheduler ticks, in ms */

static struct termios saved;
static char buf[64];
static volatile int interrupts;

/* read(2) without libc, so that -EINTR is visible as it is. */
static long rd(size_t count)
{
    long ret;

    memset(buf, 0, sizeof(buf));
    asm volatile("syscall" : "=a"(ret)
                 : "a"(SYS_read), "D"((long)TTY), "S"(buf), "d"(count)
                 : "rcx", "r11", "memory");
    return ret;
}

static void type(const char *text)
{
    while (*text)
        ioctl(TTY, TIOCSTI, text++);
}

static void pause_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * MS };

    nanosleep(&ts, NULL);
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / MS;
}

/* Type `text` from a child, one byte every `gap` ms. */
static int type_later(const char *text, long gap)
{
    int pid = fork();

    if (pid == 0) {
        for (char one[2] = { 0 }; (one[0] = *text); text++) {
            pause_ms(gap);
            type(one);
        }
        _exit(0);
    }
    return pid;
}

static void set_mode(unsigned iflag, unsigned lflag, int vmin, int vtime, int how)
{
    struct termios t = saved;

    t.c_iflag = iflag;
    t.c_lflag = lflag;
    t.c_cc[VMIN] = (uint8_t)vmin;
    t.c_cc[VTIME] = (uint8_t)vtime;
    tcsetattr(TTY, how, &t);
}

static void raw_mode(int vmin, int vtime)
{
    set_mode(0, 0, vmin, vtime, TCSAFLUSH);
}

static bool ready(void)
{
    struct pollfd p = { .fd = TTY, .events = POLLIN };

    return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}

static void on_interrupt(int sig)
{
    (void)sig;
    interrupts++;
}

static int setup(void)
{
    struct sigaction act = { 0 };
    int pgrp = getpgrp();

    /* As in a shell: taking the terminal back from a child must not stop us. */
    signal(SIGTTOU, SIG_IGN);
    act.sa_handler = on_interrupt;
    return tcgetattr(TTY, &saved) || tcsetpgrp(TTY, pgrp) ||
           sigaction(SIGINT, &act, NULL);
}

static int teardown(void)
{
    struct sigaction act = { 0 };

    act.sa_handler = SIG_DFL;
    sigaction(SIGINT, &act, NULL);
    signal(SIGTTOU, SIG_DFL);
    return tcsetattr(TTY, TCSAFLUSH, &saved);
}

static int test_vmin0_vtime0(void)
{
    raw_mode(0, 0);
    TEST_ASSERT_EQ(rd(8), 0, "an idle terminal reads 0 at once");
    type("xy");
    TEST_ASSERT_EQ(rd(8), 2, "a read takes what is there");
    TEST_ASSERT_STR_EQ(buf, "xy", "in order");
    return TEST_PASS;
}

static int test_vtime_only(void)
{
    long start, took;
    int pid;

    raw_mode(0, 3);
    start = now_ms();
    TEST_ASSERT_EQ(rd(8), 0, "no input before the timeout");
    took = now_ms() - start;
    TEST_ASSERT_GE(took, 3 * DECISEC - SLACK, "the read waits for VTIME");
    TEST_ASSERT_LT(took, 20 * DECISEC, "and not much longer");

    raw_mode(0, 50);
    start = now_ms();
    pid = type_later("k", 50);
    TEST_ASSERT_EQ(rd(8), 1, "a byte ends the read");
    TEST_ASSERT_LT(now_ms() - start, 40 * DECISEC, "without the full timeout");
    waitpid(pid, NULL, 0);
    /* The cancelled timer must be gone: a second one works as usual. */
    raw_mode(0, 1);
    TEST_ASSERT_EQ(rd(8), 0, "the next timed read times out");
    return TEST_PASS;
}

static int test_vmin(void)
{
    int pid;

    raw_mode(3, 0);
    pid = type_later("abcd", 20);
    TEST_ASSERT_EQ(rd(8), 3, "the read collects VMIN bytes");
    TEST_ASSERT_STR_EQ(buf, "abc", "in order");
    waitpid(pid, NULL, 0);

    raw_mode(5, 0);
    type("abc");
    TEST_ASSERT_EQ(rd(2), 2, "a full buffer ends the read before VMIN");
    return TEST_PASS;
}

static int test_vmin_and_vtime(void)
{
    long start;
    int pid;

    raw_mode(5, 2);
    start = now_ms();
    /* 400 ms of silence is longer than VTIME, which must not count yet. */
    pid = type_later("a", 400);
    TEST_ASSERT_EQ(rd(8), 1, "the timer ends the read after the first byte");
    TEST_ASSERT_GE(now_ms() - start, 400 + 2 * DECISEC - 2 * SLACK,
                   "and starts at that byte");
    waitpid(pid, NULL, 0);

    type("12345");
    TEST_ASSERT_EQ(rd(8), 5, "VMIN bytes end the read at once");
    return TEST_PASS;
}

static int test_icrnl(void)
{
    raw_mode(1, 0);
    type("a\r");
    TEST_ASSERT_EQ(rd(8), 2, "read");
    TEST_ASSERT_STR_EQ(buf, "a\r", "a carriage return is data without ICRNL");
    set_mode(ICRNL, 0, 1, 0, TCSAFLUSH);
    type("a\r");
    TEST_ASSERT_EQ(rd(8), 2, "read");
    TEST_ASSERT_STR_EQ(buf, "a\n", "and a newline with it, in raw mode too");
    return TEST_PASS;
}

static int test_canonical_lines(void)
{
    int pid;

    set_mode(ICRNL, ICANON, 1, 0, TCSAFLUSH);
    type("one\rtwo\n");
    TEST_ASSERT_EQ(rd(sizeof(buf)), 4, "a read returns one line");
    TEST_ASSERT_STR_EQ(buf, "one\n", "the first");
    TEST_ASSERT_EQ(rd(2), 2, "a small read returns part of a line");
    TEST_ASSERT_STR_EQ(buf, "tw", "its start");
    TEST_ASSERT_EQ(rd(8), 2, "and the next one the rest");
    TEST_ASSERT_STR_EQ(buf, "o\n", "up to the newline");

    type("bad\x15gone\x7f\x7fod\n");
    TEST_ASSERT_EQ(rd(8), 5, "kill and erase edit the line");
    TEST_ASSERT_STR_EQ(buf, "good\n", "before it is read");

    type("ab\x04\x04");
    TEST_ASSERT_EQ(rd(8), 2, "VEOF ends a line without a newline");
    TEST_ASSERT_EQ(rd(8), 0, "and is end of file on an empty one");

    pid = type_later("hi\n", 20);
    TEST_ASSERT_EQ(rd(8), 3, "a waiting read gets the whole line");
    TEST_ASSERT_STR_EQ(buf, "hi\n", "once it is complete");
    waitpid(pid, NULL, 0);
    return TEST_PASS;
}

static int test_canonical_burst(void)
{
    char line[8] = "aaaaaa\n";

    /* More than the line buffer holds, in lines that all fit. */
    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    for (int i = 0; i < 60; i++) {
        line[0] = (char)('A' + i % 26);
        type(line);
    }
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_EQ(rd(sizeof(buf)), 7, "every line arrives whole");
        TEST_ASSERT_EQ(buf[0], 'A' + i % 26, "and in order");
    }
    return TEST_PASS;
}

static int test_mode_switch(void)
{
    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    type("part");
    TEST_ASSERT(!ready(), "an unfinished line is not readable");
    set_mode(0, 0, 1, 0, TCSANOW);
    type("ial");
    TEST_ASSERT_EQ(rd(16), 7, "raw mode takes over the unfinished line");
    TEST_ASSERT_STR_EQ(buf, "partial", "ahead of newer input");
    return TEST_PASS;
}

static int test_poll(void)
{
    raw_mode(3, 0);
    TEST_ASSERT(!ready(), "nothing to read");
    type("ab");
    TEST_ASSERT(!ready(), "fewer than VMIN bytes would still wait");
    type("c");
    TEST_ASSERT(ready(), "VMIN bytes are ready");

    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    type("ab");
    TEST_ASSERT(!ready(), "half a line is not ready");
    type("\n");
    TEST_ASSERT(ready(), "a line is ready before anyone reads");
    TEST_ASSERT_EQ(rd(8), 3, "and is still there to read");
    type("\x04");
    TEST_ASSERT(ready(), "end of file is ready");
    TEST_ASSERT_EQ(rd(8), 0, "and reads 0");
    return TEST_PASS;
}

static int test_signal_characters(void)
{
    static const unsigned modes[] = { ISIG, ISIG | ICANON };
    int pid;

    for (int i = 0; i < 2; i++) {
        set_mode(0, modes[i], 1, 0, TCSAFLUSH);
        interrupts = 0;
        type("\x03");
        TEST_ASSERT_EQ(interrupts, 1, "^C works before anyone reads");

        pid = type_later("\x03", 30);
        TEST_ASSERT_EQ(rd(8), -EINTR, "^C ends a waiting read");
        TEST_ASSERT_EQ(interrupts, 2, "and runs the handler");
        waitpid(pid, NULL, 0);
    }

    type("lost\x03kept\n");
    TEST_ASSERT_EQ(rd(16), 5, "a signal character discards the line before it");
    TEST_ASSERT_STR_EQ(buf, "kept\n", "and not what follows");

    raw_mode(1, 0);
    type("\x03");
    TEST_ASSERT_EQ(rd(8), 1, "without ISIG it is data");
    return TEST_PASS;
}

/* ^C has to stop a program that never looks at the terminal. */
static int test_interrupt_busy_program(void)
{
    int status;
    int pid = fork();

    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        setpgid(0, 0);
        for (;;)
            ;
    }
    setpgid(pid, pid);
    set_mode(0, ISIG, 1, 0, TCSAFLUSH);
    tcsetpgrp(TTY, pid);
    interrupts = 0;
    pause_ms(30);
    type("\x03");
    waitpid(pid, &status, 0);
    tcsetpgrp(TTY, getpgrp());
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT,
                "^C ends the foreground program");
    TEST_ASSERT_EQ(interrupts, 0, "and not the one in the background");
    return TEST_PASS;
}

/* A background program that uses the terminal stops, and the interrupted call
 * goes on by itself once the program is in the foreground. */
static int test_background_access(void)
{
    int status;
    int pid;

    signal(SIGTTOU, SIG_IGN);
    tcsetpgrp(TTY, getpgrp());
    pid = fork();
    if (pid == 0) {
        struct termios t;

        signal(SIGTTOU, SIG_DFL);
        setpgid(0, 0);
        if (rd(8) != 3 || strcmp(buf, "go\n") != 0)
            _exit(1);
        if (tcgetattr(TTY, &t) < 0 || tcsetattr(TTY, TCSANOW, &t) < 0)
            _exit(2);
        _exit(0);
    }
    setpgid(pid, pid);
    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    type("go\n");

    TEST_ASSERT_EQ(waitpid(pid, &status, WUNTRACED), pid, "wait for the reader");
    TEST_ASSERT(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTIN,
                "a background read stops the program");
    tcsetpgrp(TTY, pid);
    kill(-pid, SIGCONT);
    waitpid(pid, &status, 0);
    tcsetpgrp(TTY, getpgrp());
    TEST_ASSERT(WIFEXITED(status), "it runs on in the foreground");
    TEST_ASSERT_EQ(WEXITSTATUS(status), 0, "and its read got the line");

    pid = fork();
    if (pid == 0) {
        signal(SIGTTOU, SIG_DFL);
        setpgid(0, 0);
        set_mode(0, ECHO, 1, 0, TCSANOW);
        _exit(0);
    }
    TEST_ASSERT_EQ(waitpid(pid, &status, WUNTRACED), pid, "wait for the writer");
    TEST_ASSERT(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTOU,
                "changing the settings from the background stops it too");
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
                "a stopped program can be killed");

    pid = fork();
    if (pid == 0) {
        signal(SIGTTIN, SIG_IGN);
        setpgid(0, 0);
        _exit(rd(8) == -EIO ? 0 : 1);
    }
    waitpid(pid, &status, 0);
    signal(SIGTTOU, SIG_DFL);
    TEST_ASSERT_EQ(status, 0, "with SIGTTIN ignored the read fails instead");
    return TEST_PASS;
}

static int test_signal_during_vtime(void)
{
    int me = getpid();
    int pid;

    raw_mode(0, 50);
    interrupts = 0;
    pid = fork();
    if (pid == 0) {
        pause_ms(50);
        kill(me, SIGINT);
        _exit(0);
    }
    TEST_ASSERT_EQ(rd(8), -EINTR, "a signal ends a timed read");
    TEST_ASSERT_EQ(interrupts, 1, "and runs the handler");
    waitpid(pid, NULL, 0);
    return TEST_PASS;
}

static int test_nonblocking(void)
{
    int fl = fcntl(TTY, F_GETFL, 0);
    long raw, canon, polled, line;

    TEST_ASSERT_EQ(fcntl(TTY, F_SETFL, fl | O_NONBLOCK), 0, "set O_NONBLOCK");
    raw_mode(1, 0);
    raw = rd(8);
    raw_mode(0, 0);
    polled = rd(8);
    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    type("ab");
    canon = rd(8);
    type("\n");
    line = rd(8);
    /* Restore first: the flag is shared with every process on this terminal. */
    fcntl(TTY, F_SETFL, fl);

    TEST_ASSERT_EQ(raw, -EAGAIN, "no input is not end of file");
    TEST_ASSERT_EQ(polled, 0, "VMIN = 0 and VTIME = 0 still reads 0");
    TEST_ASSERT_EQ(canon, -EAGAIN, "nor is an unfinished line");
    TEST_ASSERT_EQ(line, 3, "which is still there when it is complete");
    return TEST_PASS;
}

static int test_input_mapping(void)
{
    set_mode(INLCR, 0, 1, 0, TCSAFLUSH);
    type("a\n");
    rd(8);
    TEST_ASSERT_STR_EQ(buf, "a\r", "INLCR");
    set_mode(IGNCR | ICRNL, 0, 1, 0, TCSAFLUSH);
    type("a\rb");
    rd(8);
    TEST_ASSERT_STR_EQ(buf, "ab", "IGNCR goes before ICRNL");
    set_mode(ISTRIP, 0, 1, 0, TCSAFLUSH);
    type("\xe1");
    rd(8);
    TEST_ASSERT_STR_EQ(buf, "a", "ISTRIP");
    return TEST_PASS;
}

static int test_line_editing(void)
{
    struct termios t;

    set_mode(IUTF8, ICANON | IEXTEN, 1, 0, TCSAFLUSH);
    type("one two  \x17" "2\n");
    rd(sizeof(buf));
    TEST_ASSERT_STR_EQ(buf, "one 2\n", "VWERASE takes a word and what follows it");
    type("a\x16\x7f" "b\x16\n\n");
    rd(sizeof(buf));
    TEST_ASSERT_STR_EQ(buf, "a\x7f" "b\n\n", "VLNEXT makes the next character data");
    type("a\xc3\xa4\x7f" "b\n");
    rd(sizeof(buf));
    TEST_ASSERT_STR_EQ(buf, "ab\n", "VERASE takes a whole UTF-8 character");
    TEST_ASSERT(!ready(), "and nothing is left over");

    tcgetattr(TTY, &t);
    t.c_cc[VEOL] = ';';
    tcsetattr(TTY, TCSANOW, &t);
    type("x;y\n");
    TEST_ASSERT_EQ(rd(8), 2, "VEOL ends a line");
    TEST_ASSERT_STR_EQ(buf, "x;", "and is part of it");
    TEST_ASSERT_EQ(rd(8), 2, "the rest is another one");

    t.c_cc[VEOL] = _POSIX_VDISABLE;
    t.c_cc[VERASE] = _POSIX_VDISABLE;
    tcsetattr(TTY, TCSANOW, &t);
    ioctl(TTY, TIOCSTI, "a");
    ioctl(TTY, TIOCSTI, "");
    type("\n");
    TEST_ASSERT_EQ(rd(8), 3, "a character that is switched off matches nothing");
    type("ab\x04");
    TEST_ASSERT_EQ(rd(2), 2, "a read of exactly what VEOF ended");
    TEST_ASSERT(!ready(), "is not followed by an end of file");
    return TEST_PASS;
}

static int test_long_line(void)
{
    static char line[5000];
    ssize_t n;

    set_mode(0, ICANON, 1, 0, TCSAFLUSH);
    for (int i = 0; i < 4200; i++)
        ioctl(TTY, TIOCSTI, "z");
    TEST_ASSERT(!ready(), "the line has no end yet");
    type("\n");
    n = read(TTY, line, sizeof(line));
    TEST_ASSERT_EQ(n, 4096, "a line that is too long is cut off");
    TEST_ASSERT_EQ(line[n - 1], '\n', "and can still be ended");
    return TEST_PASS;
}

static int test_typed_ahead(void)
{
    raw_mode(1, 0);
    type("frr\x7f os\rnext");
    set_mode(ICRNL, ICANON, 1, 0, TCSANOW);
    TEST_ASSERT_EQ(rd(32), 6, "canonical mode edits what was typed before it");
    TEST_ASSERT_STR_EQ(buf, "fr os\n", "and maps it");
    type("\n");
    rd(32);
    TEST_ASSERT_STR_EQ(buf, "next\n", "the line that was not finished goes on");
    return TEST_PASS;
}

static int test_noflsh(void)
{
    set_mode(0, ISIG | ICANON | NOFLSH, 1, 0, TCSAFLUSH);
    interrupts = 0;
    type("ab\x03" "c\n");
    TEST_ASSERT_EQ(interrupts, 1, "the signal is sent");
    TEST_ASSERT_EQ(rd(8), 4, "and the line is kept");
    return TEST_PASS;
}

static int test_queue_ioctls(void)
{
    int waiting = -1;

    raw_mode(1, 0);
    type("abc");
    TEST_ASSERT_EQ(ioctl(TTY, FIONREAD, &waiting), 0, "FIONREAD");
    TEST_ASSERT_EQ(waiting, 3, "counts what can be read");
    TEST_ASSERT_EQ(tcflush(TTY, TCIFLUSH), 0, "tcflush");
    TEST_ASSERT(!ready(), "discards it");
    TEST_ASSERT_EQ(tcflush(TTY, 7), -1, "there is no such queue");
    TEST_ASSERT_EQ(tcdrain(TTY), 0, "tcdrain");
    return TEST_PASS;
}

/* ^S holds output back, and ^Q lets it go on. */
static int test_flow_control(void)
{
    struct pollfd p = { .fd = TTY, .events = POLLOUT };
    int status;
    int pid;

    set_mode(IXON, 0, 1, 0, TCSAFLUSH);
    type("\x13");
    TEST_ASSERT_EQ(poll(&p, 1, 0), 0, "^S: the terminal takes no output");
    pid = fork();
    if (pid == 0)
        _exit(write(TTY, " ", 1) == 1 ? 0 : 1);
    pause_ms(50);
    TEST_ASSERT_EQ(waitpid(pid, &status, WNOHANG), 0, "a writer waits");
    type("\x11");
    TEST_ASSERT_EQ(waitpid(pid, &status, 0), pid, "until ^Q");
    TEST_ASSERT_EQ(status, 0, "and its write succeeds");
    TEST_ASSERT(!ready(), "neither character is input");

    TEST_ASSERT_EQ(tcflow(TTY, TCOOFF), 0, "tcflow does the same");
    TEST_ASSERT_EQ(poll(&p, 1, 0), 0, "stopped");
    raw_mode(1, 0);
    TEST_ASSERT_EQ(poll(&p, 1, 0), 1, "output never stays stopped without IXON");
    return TEST_PASS;
}

static volatile int resized;

static void on_resize(int sig)
{
    (void)sig;
    resized++;
}

static int test_window_size(void)
{
    struct winsize before, ws;

    signal(SIGWINCH, on_resize);
    resized = 0;
    TEST_ASSERT_EQ(ioctl(TTY, TIOCGWINSZ, &before), 0, "read the size");
    TEST_ASSERT(before.ws_row && before.ws_col, "the console has one");
    ws = before;
    ioctl(TTY, TIOCSWINSZ, &ws);
    TEST_ASSERT_EQ(resized, 0, "the same size is no change");
    ws.ws_row++;
    ioctl(TTY, TIOCSWINSZ, &ws);
    TEST_ASSERT_EQ(resized, 1, "a new one sends SIGWINCH");
    ioctl(TTY, TIOCGWINSZ, &ws);
    TEST_ASSERT_EQ(ws.ws_row, before.ws_row + 1, "and is kept");
    ioctl(TTY, TIOCSWINSZ, &before);
    signal(SIGWINCH, SIG_DFL);
    return TEST_PASS;
}

static int test_tostop(void)
{
    int status;
    int pid;

    set_mode(0, TOSTOP, 1, 0, TCSAFLUSH);
    pid = fork();
    if (pid == 0) {
        signal(SIGTTOU, SIG_DFL);
        setpgid(0, 0);
        _exit(write(TTY, " ", 1) == 1 ? 0 : 1);
    }
    waitpid(pid, &status, WUNTRACED);
    TEST_ASSERT(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTOU,
                "background output stops the program");
    raw_mode(1, 0);
    kill(pid, SIGCONT);
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "without TOSTOP the write goes on");
    return TEST_PASS;
}

static int test_session(void)
{
    int status;
    int pid;

    TEST_ASSERT_EQ(tcgetsid(TTY), getppid(), "the console belongs to the session of the shell");
    pid = fork();
    if (pid == 0) {
        int pgrp;

        if (setsid() != getpid() || getpgrp() != getpid())
            _exit(1);
        if (setsid() != -1)
            _exit(2);
        /* Not its terminal any more: no job control, and no way to take it. */
        pgrp = getpid();
        if (ioctl(TTY, TIOCSPGRP, &pgrp) != -1 || ioctl(TTY, TIOCSCTTY, 0) != -1)
            _exit(3);
        if (setpgid(0, 0) != -1)
            _exit(4);
        _exit(0);
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT_EQ(status, 0, "a new session has no terminal");
    TEST_ASSERT_EQ(tcgetsid(TTY), getppid(), "and its end changes nothing");
    TEST_ASSERT_EQ(setpgid(getpid(), 0x7ffffff), -1, "there is no such group");
    return TEST_PASS;
}

static int test_isatty(void)
{
    int pair[2];

    TEST_ASSERT(isatty(TTY), "the console is a terminal");
    TEST_ASSERT_EQ(pipe(pair), 0, "pipe");
    TEST_ASSERT(!isatty(pair[0]), "a pipe is not");
    close(pair[0]);
    close(pair[1]);
    TEST_ASSERT(!isatty(99), "nor is a closed descriptor");
    return TEST_PASS;
}

static int test_sti_bad_pointer(void)
{
    TEST_ASSERT_EQ(ioctl(TTY, TIOCSTI, NULL), -1, "TIOCSTI needs a byte");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "tty_vmin0_vtime0", test_vmin0_vtime0, false },
    { "tty_vtime_only", test_vtime_only, false },
    { "tty_vmin", test_vmin, false },
    { "tty_vmin_and_vtime", test_vmin_and_vtime, false },
    { "tty_icrnl", test_icrnl, false },
    { "tty_input_mapping", test_input_mapping, false },
    { "tty_canonical_lines", test_canonical_lines, false },
    { "tty_canonical_burst", test_canonical_burst, false },
    { "tty_line_editing", test_line_editing, false },
    { "tty_long_line", test_long_line, false },
    { "tty_mode_switch", test_mode_switch, false },
    { "tty_typed_ahead", test_typed_ahead, false },
    { "tty_poll", test_poll, false },
    { "tty_signal_characters", test_signal_characters, false },
    { "tty_noflsh", test_noflsh, false },
    { "tty_queue_ioctls", test_queue_ioctls, false },
    { "tty_flow_control", test_flow_control, false },
    { "tty_window_size", test_window_size, false },
    { "tty_interrupt_busy_program", test_interrupt_busy_program, false },
    { "tty_background_access", test_background_access, false },
    { "tty_tostop", test_tostop, false },
    { "tty_session", test_session, false },
    { "tty_signal_during_vtime", test_signal_during_vtime, false },
    { "tty_nonblocking", test_nonblocking, false },
    { "tty_isatty", test_isatty, false },
    { "tty_sti_bad_pointer", test_sti_bad_pointer, false },
};

struct test_suite test_tty = {
    .name = "Terminal Input",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
    .setup = setup,
    .teardown = teardown,
};
