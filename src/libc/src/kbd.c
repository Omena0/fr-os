/*
 * kbd.c — libc wrapper for the keyboard typematic syscall.
 */
#include <errno.h>
#include <kbd.h>
#include <sys/syscall.h>

extern long __syscall1(long number, long a1);

int kbd_state(uint64_t *mask)
{
    long ret = __syscall1(SYS_kbd_state, (long)mask);

    if (ret < 0) {
        __errno = (int)-ret;
        return -1;
    }
    return 0;
}

int kbd_typematic(int value)
{
    long ret = __syscall1(SYS_kbd_typematic, (long)value);

    if (ret < 0) {
        __errno = (int)-ret;
        return -1;
    }
    return (int)ret;
}

int kbd_poll_mode(struct termios *saved)
{
    struct termios t;

    if (tcgetattr(0, saved) < 0)
        return -1;
    t = *saved;
    cfmakeraw(&t);
    t.c_oflag = saved->c_oflag;
    t.c_cc[VMIN] = 0;
    return tcsetattr(0, TCSANOW, &t);
}
