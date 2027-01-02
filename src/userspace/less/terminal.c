/*
 * terminal.c - keys, and the rows of the screen. See terminal.h.
 */
#include "terminal.h"
#include "document.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* How long the rest of a sequence may take after Escape, in milliseconds. */
#define SEQUENCE_TIME 50

struct row {
    char *wanted, *shown;
};

static int keys = -1;           /* where they come from: standard input can be the text */
static struct termios before;
static bool active, uses_alternate;
static int rows = 24, columns = 80;
static struct row *screen;
static volatile sig_atomic_t interrupted, resized, ending;

static unsigned char waiting[64];       /* bytes that were read and are no key yet */
static size_t waiting_count;

static void on_signal(int number)
{
    if (number == SIGINT)
        interrupted = 1;
    else if (number == SIGWINCH)
        resized = 1;
    else
        ending = 1;
}

bool terminal_interrupted(void)
{
    bool was = interrupted;

    interrupted = 0;
    return was;
}

static void free_rows(void)
{
    for (int i = 0; screen && i < rows; i++) {
        free(screen[i].wanted);
        free(screen[i].shown);
    }
    free(screen);
    screen = NULL;
}

void terminal_measure(void)
{
    struct winsize size;

    free_rows();
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_row && size.ws_col) {
        rows = size.ws_row > 1 ? size.ws_row : 2;
        columns = size.ws_col;
    }
    screen = allocate((size_t)rows * sizeof(*screen));
    resized = 0;
}

void terminal_forget(void)
{
    terminal_measure();
    fputs(PLAIN "\033[2J", stdout);
}

int terminal_rows(void)
{
    return rows;
}

int terminal_columns(void)
{
    return columns;
}

static void start(void)
{
    struct termios raw = before;

    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);  /* ^C stays a signal: it ends a long search */
    raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    raw.c_cc[VSUSP] = _POSIX_VDISABLE;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(keys, TCSADRAIN, &raw);
    if (uses_alternate)
        fputs("\033[?1049h", stdout);
    active = true;
    terminal_forget();
}

bool terminal_enter(bool alternate)
{
    struct sigaction action = { .sa_handler = on_signal };      /* without SA_RESTART */

    keys = isatty(STDIN_FILENO) ? STDIN_FILENO : open("/dev/tty", O_RDONLY | O_CLOEXEC);
    if (keys < 0 || tcgetattr(keys, &before) < 0)
        return false;
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGWINCH, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    uses_alternate = alternate;
    start();
    return true;
}

void terminal_leave(void)
{
    if (!active)
        return;
    active = false;
    printf("\033[%d;1H" PLAIN "\033[K", rows);
    if (uses_alternate)
        fputs("\033[?1049l", stdout);
    fflush(stdout);
    tcsetattr(keys, TCSADRAIN, &before);
}

void terminal_suspend(void)
{
    terminal_leave();
    kill(0, SIGTSTP);           /* with the programs that write to us */
    start();
}

/* ------------------------------------------------------------- drawing ----- */

void terminal_set_row(int row, const char *text)
{
    free(screen[row].wanted);
    screen[row].wanted = strcpy(allocate(strlen(text) + 1), text);
}

void terminal_draw(void)
{
    for (int i = 0; i < rows; i++) {
        struct row *row = &screen[i];

        if (!row->wanted || (row->shown && !strcmp(row->shown, row->wanted)))
            continue;
        /* Cleared first: the cursor waits in the last column of a row that is full. */
        printf("\033[%d;1H" PLAIN "\033[K%s" PLAIN, i + 1, row->wanted);
        free(row->shown);
        row->shown = row->wanted;
        row->wanted = NULL;
    }
    printf("\033[%d;%dH", rows, columns);
    fflush(stdout);
}

/* ---------------------------------------------------------------- keys ----- */

/* Wait for more bytes. Returns 0 if there are some, and otherwise what came first. */
static int wait_for_bytes(int fd, int timeout)
{
    struct pollfd files[2] = { { .fd = keys, .events = POLLIN }, { .fd = fd, .events = POLLIN } };
    ssize_t n;

    if (ending)
        return KEY_END_OF_INPUT;
    if (interrupted || resized || poll(files, fd < 0 ? 1 : 2, timeout) <= 0) {
        if (resized)
            terminal_forget();
        return ending ? KEY_END_OF_INPUT : KEY_NONE;
    }
    if (!files[0].revents)
        return KEY_INPUT;
    n = read(keys, waiting + waiting_count, sizeof(waiting) - waiting_count);
    if (n <= 0)
        return n < 0 && errno == EINTR && !ending ? KEY_NONE : KEY_END_OF_INPUT;
    waiting_count += (size_t)n;
    return 0;
}

static int take(size_t count, int key)
{
    waiting_count -= count;
    memmove(waiting, waiting + count, waiting_count);
    return key;
}

/* What ESC [ and ESC O mean, from the last character, or the number before it. */
static int meaning(int last, int number)
{
    switch (last) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        return number == 1 || number == 7 ? KEY_HOME : number == 4 || number == 8 ? KEY_END
             : number == 5 ? KEY_PAGE_UP : number == 6 ? KEY_PAGE_DOWN : KEY_NONE;
    }
    return KEY_NONE;
}

int terminal_key(int fd, int timeout)
{
    int other = 0, number = 0;

    while (!waiting_count)
        if ((other = wait_for_bytes(fd, timeout)) != 0)
            return other;
    if (waiting[0] != '\033')
        return take(1, waiting[0]);
    if (waiting_count == 1 && wait_for_bytes(-1, SEQUENCE_TIME))
        return take(1, KEY_ESCAPE);
    if (waiting[1] != '[' && waiting[1] != 'O')
        return take(2, KEY_ALT + waiting[1]);
    for (size_t i = 2;; i++) {
        if (i == waiting_count && (i == sizeof(waiting) || wait_for_bytes(-1, SEQUENCE_TIME)))
            return take(waiting_count, KEY_NONE);
        if (waiting[i] >= '@')
            return take(i + 1, meaning(waiting[i], number));
        if (waiting[i] >= '0' && waiting[i] <= '9' && number < 1000)
            number = number * 10 + waiting[i] - '0';
    }
}

/* Remove the last character, which can have several bytes. */
static void remove_last(char *line)
{
    size_t length = strlen(line);

    while (length && ((unsigned char)line[--length] & 0xC0) == 0x80)
        ;
    line[length] = '\0';
}

bool terminal_ask(const char *prompt, char *line, size_t size, const char *previous)
{
    for (;;) {
        size_t length = strlen(line);
        int key;

        printf("\033[%d;1H" PLAIN "\033[K%s%s", rows, prompt, line);
        fflush(stdout);
        free(screen[rows - 1].shown);
        screen[rows - 1].shown = NULL;
        key = terminal_key(-1, -1);
        if (key == KEY_END_OF_INPUT || key == KEY_ESCAPE || terminal_interrupted())
            return false;
        if (key == '\r' || key == '\n')
            return true;
        if (key == '\b' || key == 127) {
            if (!length)
                return false;
            remove_last(line);
        } else if (key == CONTROL('U')) {
            line[0] = '\0';
        } else if (key == CONTROL('W')) {
            while (length && line[length - 1] == ' ')
                line[--length] = '\0';
            while (length && line[length - 1] != ' ')
                line[--length] = '\0';
        } else if (key == KEY_UP && previous) {
            snprintf(line, size, "%s", previous);
        } else if (key >= ' ' && key < KEY_NONE && length + 1 < size) {
            line[length] = (char)key;
            line[length + 1] = '\0';
        }
    }
}
