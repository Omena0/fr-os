/*
 * termios.c - terminal control, over the terminal ioctls.
 */
#include <termios.h>
#include <errno.h>

extern int sys_ioctl(int fd, unsigned long request, ...);

int tcgetattr(int fd, struct termios *t)
{
    return sys_ioctl(fd, TCGETS, t);
}

int tcsetattr(int fd, int optional_actions, const struct termios *t)
{
    unsigned long request;

    switch (optional_actions) {
    case TCSANOW:
        request = TCSETS;
        break;
    case TCSADRAIN:
        request = TCSETSW;
        break;
    case TCSAFLUSH:
        request = TCSETSF;
        break;
    default:
        errno = EINVAL;
        return -1;
    }
    return sys_ioctl(fd, request, (struct termios *)t);
}

void cfmakeraw(struct termios *t)
{
    t->c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL |
                    IXON);
    t->c_oflag &= ~OPOST;
    t->c_cflag = (t->c_cflag & ~(CSIZE | PARENB)) | CS8;
    t->c_lflag &= ~(ICANON | ISIG | IEXTEN | ECHO | ECHONL);
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

int tcgetpgrp(int fd)
{
    int pgrp;
    int rc = sys_ioctl(fd, TIOCGPGRP, &pgrp);

    return rc < 0 ? rc : pgrp;
}

int tcsetpgrp(int fd, int pgrp)
{
    return sys_ioctl(fd, TIOCSPGRP, &pgrp);
}

int tcgetsid(int fd)
{
    int sid;
    int rc = sys_ioctl(fd, TIOCGSID, &sid);

    return rc < 0 ? rc : sid;
}

/* write() returns when the terminal has everything, so there is nothing to wait
 * for. It is still an error if `fd` is not a terminal. */
int tcdrain(int fd)
{
    struct termios t;

    return tcgetattr(fd, &t);
}

int tcflush(int fd, int queue)
{
    return sys_ioctl(fd, TCFLSH, (long)queue);
}

int tcflow(int fd, int action)
{
    return sys_ioctl(fd, TCXONC, (long)action);
}

/* A break is a state of a serial line, and no terminal here has one. */
int tcsendbreak(int fd, int duration)
{
    (void)duration;
    return tcdrain(fd);
}

speed_t cfgetospeed(const struct termios *t)
{
    return t->c_cflag & CBAUD;
}

speed_t cfgetispeed(const struct termios *t)
{
    return cfgetospeed(t);
}

int cfsetospeed(struct termios *t, speed_t speed)
{
    if (speed & ~CBAUD) {
        errno = EINVAL;
        return -1;
    }
    t->c_cflag = (t->c_cflag & ~CBAUD) | speed;
    return 0;
}

/* There is one speed. B0 for input means the same as for output. */
int cfsetispeed(struct termios *t, speed_t speed)
{
    return speed == B0 ? 0 : cfsetospeed(t, speed);
}
