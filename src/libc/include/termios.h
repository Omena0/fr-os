/*
 * termios.h - terminal attributes.
 *
 * The structure and the flag and index constants are the kernel's
 * (uapi/syscall.h). docs/src/drivers/input-driver.md lists the flags that the
 * console acts on.
 */
#ifndef TERMIOS_H
#define TERMIOS_H

#include <uapi/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2

int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int optional_actions, const struct termios *t);

/* Turn off everything that is done to input and output: line editing, echo,
 * signal characters, and the mapping of newlines both ways. A read then waits for
 * one byte, and printing "\n" needs a "\r" to go with it. */
void cfmakeraw(struct termios *t);

int tcgetpgrp(int fd);
int tcsetpgrp(int fd, int pgrp);
int tcgetsid(int fd);

int tcdrain(int fd);                /* wait until all output has been shown */
int tcflush(int fd, int queue);     /* discard: TCIFLUSH, TCOFLUSH, TCIOFLUSH */
int tcflow(int fd, int action);     /* TCOOFF, TCOON, TCIOFF, TCION */
int tcsendbreak(int fd, int duration);

/* The line speed. It is kept, and has no effect. */
typedef uint32_t speed_t;
typedef uint32_t tcflag_t;
typedef uint8_t cc_t;
speed_t cfgetispeed(const struct termios *t);
speed_t cfgetospeed(const struct termios *t);
int cfsetispeed(struct termios *t, speed_t speed);
int cfsetospeed(struct termios *t, speed_t speed);

#ifdef __cplusplus
}
#endif

#endif /* TERMIOS_H */
