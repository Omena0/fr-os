/*
 * uapi/sched.h - clone(2) and clone3(2). The numbers are those of Linux.
 */
#ifndef UAPI_SCHED_H
#define UAPI_SCHED_H

#include <stdint.h>

/* What parent and child share, and what else happens. The lowest byte of the flags of clone(2)
 * is the signal that the parent gets when the child ends, or 0. */
#define CSIGNAL              0x000000ff
#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_PIDFD          0x00001000 /* open a pidfd; clone(2) puts it in *parent_tid */
#define CLONE_VFORK          0x00004000 /* wait until the child ends or calls execve */
#define CLONE_THREAD         0x00010000
#define CLONE_SYSVSEM        0x00040000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_DETACHED       0x00400000 /* has no effect */
#define CLONE_UNTRACED       0x00800000
#define CLONE_CHILD_SETTID   0x01000000
#define CLONE_IO             0x80000000
#define CLONE_CLEAR_SIGHAND  0x100000000ULL     /* clone3: no handlers, as after execve */

/* clone3(2) also gets the size, so that more can follow. */
struct clone_args {
    uint64_t flags;
    uint64_t pidfd;             /* int *, for CLONE_PIDFD */
    uint64_t child_tid;
    uint64_t parent_tid;
    uint64_t exit_signal;
    uint64_t stack;             /* the lowest address */
    uint64_t stack_size;
    uint64_t tls;
    uint64_t set_tid;           /* not supported: these have to be 0 */
    uint64_t set_tid_size;
    uint64_t cgroup;
};
#define CLONE_ARGS_SIZE_VER0 64

#endif /* UAPI_SCHED_H */
