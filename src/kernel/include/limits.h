/*
 * limits.h - how much of everything a process may use (setrlimit(2)).
 *
 * The limits are of the process, and a new one gets those of its parent. Each is checked where
 * the thing is given out: for memory in mm.c, for files in the VFS and file.c, and so on.
 */
#ifndef LIMITS_H
#define LIMITS_H

#include <spinlock.h>
#include <types.h>
#include <uapi/sysinfo.h>

struct task;
struct vfs_inode;

/* In struct sig_process. */
struct limits {
    spinlock_t lock;            /* for changes */
    struct rlimit of[RLIMIT_NLIMITS];
    u64 next_warning;           /* seconds of CPU time at which SIGXCPU comes again */
};

void limits_init(struct limits *l);
void limits_copy(struct limits *to, struct limits *from);

/* The soft limit of the process of `t`, or RLIM_INFINITY. */
u64 limit_of(const struct task *t, int resource);

/* Whether the user may have one more thread or process. Takes task_all_lock. */
bool limits_allow_task(void);

/* The same for one more real-time signal that waits for `t`. The caller holds task_all_lock. */
bool limits_allow_signal_locked(const struct task *t);

/*
 * The current process wants to write `*count` bytes at `pos`. Makes that less if only a part
 * fits below the limit. If nothing does, returns -EFBIG, and limits_file_too_large() has to be
 * called then, without locks: it sends SIGXFSZ.
 */
int limits_check_write(const struct vfs_inode *in, u64 pos, size_t *count);
void limits_file_too_large(void);
/* The same for a file that gets the length `size`, with the signal. */
int limits_check_size(const struct vfs_inode *in, u64 size);

/* On each tick: SIGXCPU or SIGKILL for the current process, if it has used its time. */
void limits_tick(struct task *t);

/* prlimit(2): `new` or `old` can be NULL. */
int limits_change(struct task *t, int resource, const struct rlimit *new, struct rlimit *old);

#endif /* LIMITS_H */
