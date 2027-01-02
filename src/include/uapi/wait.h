/*
 * uapi/wait.h - options and selectors for wait4(2) and waitid(2).
 */
#ifndef UAPI_WAIT_H
#define UAPI_WAIT_H

/* Options for both calls. */
#define WNOHANG     1            /* return at once if there is nothing to report */
#define WUNTRACED   2            /* report children that stopped */
#define WCONTINUED  8            /* report children that SIGCONT resumed */

/* waitid(2) only. wait4 always reports exits. */
#define WSTOPPED    WUNTRACED
#define WEXITED     4            /* report children that terminated */
#define WNOWAIT     0x01000000   /* leave the child to be waited for again */

/* Which children count, by the signal that the parent gets when they end. Normal are those with
 * SIGCHLD, as from fork(2), and clone(2) can make others. */
#define __WNOTHREAD 0x20000000   /* only children of the calling thread */
#define __WALL      0x40000000   /* both kinds */
#define __WCLONE    0x80000000u  /* only the others */

/* waitid(2) idtype: which children `id` selects. */
#define P_ALL       0            /* any child */
#define P_PID       1            /* the child with this pid */
#define P_PGID      2            /* children in this group; 0 is the caller's */
#define P_PIDFD     3            /* the child of this pidfd */

#endif /* UAPI_WAIT_H */
