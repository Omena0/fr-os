/*
 * pty.h - pseudo-terminals.
 *
 * posix_openpt(), grantpt(), unlockpt() and ptsname() are in stdlib.h.
 */
#ifndef PTY_H
#define PTY_H

#include <sys/types.h>
#include <termios.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Create a pair. `name`, `termp` and `winp` may be NULL; the last two are the
 * settings and the size that the slave starts with. */
int openpty(int *master, int *slave, char *name, const struct termios *termp,
            const struct winsize *winp);

/* Fork a child that leads a session on a new terminal, which is its standard input,
 * output and error. The parent gets the master. */
pid_t forkpty(int *master, char *name, const struct termios *termp,
              const struct winsize *winp);

/* Start a session on the terminal `fd` and use it for descriptors 0 to 2. */
int login_tty(int fd);

#ifdef __cplusplus
}
#endif

#endif /* PTY_H */
