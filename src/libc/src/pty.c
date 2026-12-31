/*
 * pty.c - pseudo-terminals, and the names of terminals.
 */
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uapi/device.h>

#define NAME_MAX_LEN 32

int posix_openpt(int flags)
{
    return open("/dev/ptmx", flags);
}

/* The slave belongs to the caller from the start. */
int grantpt(int fd)
{
    unsigned int number;

    return ioctl(fd, TIOCGPTN, &number);
}

int unlockpt(int fd)
{
    int locked = 0;

    return ioctl(fd, TIOCSPTLCK, &locked);
}

/* Returns the error like the pthread functions do, and sets errno too. */
static int name_error(int error)
{
    errno = error;
    return error;
}

int ptsname_r(int fd, char *buf, size_t size)
{
    unsigned int number;

    if (ioctl(fd, TIOCGPTN, &number) < 0)
        return name_error(ENOTTY);
    if ((size_t)snprintf(buf, size, "/dev/pts/%u", number) >= size)
        return name_error(ERANGE);
    return 0;
}

char *ptsname(int fd)
{
    static char name[NAME_MAX_LEN];

    return ptsname_r(fd, name, sizeof(name)) == 0 ? name : NULL;
}

int ttyname_r(int fd, char *buf, size_t size)
{
    struct stat st;
    int len;

    if (!isatty(fd) || fstat(fd, &st) < 0)
        return name_error(errno == EBADF ? EBADF : ENOTTY);
    if (st.st_rdev == DEV_CONSOLE)
        len = snprintf(buf, size, "/dev/console");
    else if (st.st_rdev == DEV_PTMX)
        len = snprintf(buf, size, "/dev/ptmx");
    else
        len = snprintf(buf, size, "/dev/pts/%u", (unsigned)DEV_MINOR(st.st_rdev));
    return (size_t)len < size ? 0 : name_error(ERANGE);
}

char *ttyname(int fd)
{
    static char name[NAME_MAX_LEN];

    return ttyname_r(fd, name, sizeof(name)) == 0 ? name : NULL;
}

char *ctermid(char *buf)
{
    static char name[L_ctermid];

    return strcpy(buf ? buf : name, "/dev/tty");
}

int openpty(int *master, int *slave, char *name, const struct termios *termp,
            const struct winsize *winp)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    int s;

    if (m < 0)
        return -1;
    s = unlockpt(m) < 0 ? -1 : ioctl(m, TIOCGPTPEER, (long)(O_RDWR | O_NOCTTY));
    if (s < 0) {
        int saved = errno;

        close(m);
        errno = saved;
        return -1;
    }
    if (termp)
        tcsetattr(s, TCSANOW, termp);
    if (winp)
        ioctl(s, TIOCSWINSZ, winp);
    if (name)
        ptsname_r(m, name, NAME_MAX_LEN);
    *master = m;
    *slave = s;
    return 0;
}

int login_tty(int fd)
{
    setsid();
    if (ioctl(fd, TIOCSCTTY, 0L) < 0)
        return -1;
    for (int i = 0; i <= 2; i++)
        if (dup2(fd, i) < 0)
            return -1;
    if (fd > 2)
        close(fd);
    return 0;
}

pid_t forkpty(int *master, char *name, const struct termios *termp,
              const struct winsize *winp)
{
    int m, s;
    pid_t pid;

    if (openpty(&m, &s, name, termp, winp) < 0)
        return -1;
    pid = fork();
    if (pid == 0) {
        close(m);
        if (login_tty(s) < 0)
            _exit(1);
        return 0;
    }
    close(s);
    if (pid < 0)
        close(m);
    else
        *master = m;
    return pid;
}
