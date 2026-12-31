/*
 * internal.h - what the files of this directory share.
 */
#ifndef TTY_INTERNAL_H
#define TTY_INTERNAL_H

#include <tty.h>

/* A consistent look at a terminal, for code that must not hold its lock. */
struct tty_state {
    struct termios termios;
    struct winsize winsize;
    u32 session;
    u32 foreground;
    size_t available;   /* bytes that a read could take */
    bool hung_up;
};

struct tty_state tty_state(struct tty *tty);

/* If the terminal still belongs to this session, take it away and send SIGHUP to
 * the foreground group. */
void tty_leave_session(struct tty *tty, u32 session);

/* TIOCNOTTY: the caller gives its controlling terminal up. */
int tty_detach(struct tty *tty);

/* Add /dev/ptmx and /dev/pts. */
void pty_init(void);

#endif /* TTY_INTERNAL_H */
