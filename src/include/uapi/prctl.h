/*
 * uapi/prctl.h - the operations of prctl(2). The values are those of Linux.
 */
#ifndef UAPI_PRCTL_H
#define UAPI_PRCTL_H

/* The signal (or 0) that this process gets when its parent ends. fork clears it, and
 * execve keeps it. GET stores an int. */
#define PR_SET_PDEATHSIG        1
#define PR_GET_PDEATHSIG        2

/* The name of the calling thread: 16 bytes with the terminator, longer ones are cut.
 * execve sets it to the name of the program. */
#define PR_SET_NAME             15
#define PR_GET_NAME             16

/* Whether this process, and not init, becomes the parent of descendants that lose
 * theirs. GET stores an int. */
#define PR_SET_CHILD_SUBREAPER  36
#define PR_GET_CHILD_SUBREAPER  37

/* A promise that execve never gives more privileges. It cannot be taken back, and
 * children inherit it. GET returns it. */
#define PR_SET_NO_NEW_PRIVS     38
#define PR_GET_NO_NEW_PRIVS     39

#endif /* UAPI_PRCTL_H */
