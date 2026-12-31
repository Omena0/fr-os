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

/* Turn off line editing, echo, signal characters and newline mapping in `t`.
 * A read then waits for one byte. */
void cfmakeraw(struct termios *t);

int tcgetpgrp(int fd);
int tcsetpgrp(int fd, int pgrp);

#ifdef __cplusplus
}
#endif

#endif /* TERMIOS_H */
