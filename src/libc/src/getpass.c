/*
 * getpass.c - ask for a password at the terminal.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define PASSWORD_MAX 512

static ssize_t read_line(int fd, char *buf, size_t size)
{
    size_t length = 0;
    char c;

    for (;;) {
        ssize_t n = read(fd, &c, 1);

        if (n < 0 || (n == 0 && !length))
            return -1;
        if (n == 0 || c == '\n')
            break;
        if (length + 1 < size)
            buf[length++] = c;
    }
    buf[length] = '\0';
    return (ssize_t)length;
}

/* Signals of the terminal have to wait, as it would stay without echo. */
char *getpass(const char *prompt)
{
    static char password[PASSWORD_MAX];
    int fd = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios old, quiet;
    sigset_t block, before;
    ssize_t length;

    if (fd < 0 || tcgetattr(fd, &old) < 0) {
        if (fd >= 0)
            close(fd);
        return NULL;
    }
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTSTP);
    sigprocmask(SIG_BLOCK, &block, &before);
    quiet = old;
    quiet.c_lflag &= ~(tcflag_t)(ECHO | ISIG);
    quiet.c_lflag |= ICANON;
    tcsetattr(fd, TCSAFLUSH, &quiet);
    write(fd, prompt, strlen(prompt));
    length = read_line(fd, password, sizeof(password));
    write(fd, "\n", 1);
    tcsetattr(fd, TCSAFLUSH, &old);
    sigprocmask(SIG_SETMASK, &before, NULL);
    close(fd);
    return length < 0 ? NULL : password;
}
