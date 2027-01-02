/*
 * cred.h - who a process acts for, and what that allows.
 *
 * The real ids say who started the process, and the effective ones who it acts for, which is
 * what counts. They differ while a program with the set-user-ID bit runs. The saved ones are
 * those that it can go back to. For files, others can count than the effective ones: a file
 * server has those of its client there (setfsuid), which do not let the client send it signals.
 * All threads of a process share one struct cred.
 */
#ifndef CRED_H
#define CRED_H

#include <types.h>
#include <uapi/syscall.h>

struct task;

struct cred {
    u32 uid, euid, suid;
    u32 gid, egid, sgid;
    u32 fsuid, fsgid;           /* for files; follow the effective ones */
    u32 group_count;
    u32 groups[NGROUPS_MAX];    /* besides egid and fsgid */
};

/* What needs more than to be a user. Numbers as on Linux. */
enum capability {
    CAP_CHOWN        = 0,
    CAP_DAC_OVERRIDE = 1,       /* ignore the permissions of files */
    CAP_FOWNER       = 3,       /* change files as their owner could */
    CAP_FSETID       = 4,       /* keep the set-user-ID bit of a file that changes */
    CAP_KILL         = 5,
    CAP_SETGID       = 6,
    CAP_SETUID       = 7,
    CAP_IPC_LOCK     = 14,      /* lock any amount of memory */
    CAP_SYS_MODULE   = 16,
    CAP_SYS_PTRACE   = 19,      /* look into the processes of others */
    CAP_SYS_ADMIN    = 21,
    CAP_SYS_BOOT     = 22,
    CAP_SYS_NICE     = 23,
    CAP_SYS_RESOURCE = 24,
    CAP_SYS_TIME     = 25,      /* set the clock */
    CAP_SYS_TTY_CONFIG = 26,
    CAP_MKNOD        = 27,      /* make a name for a device */
};

/* Whether the current process may do this. For now, root may do everything. What is about files
 * depends on fsuid. */
bool capable(enum capability what);

/* Who the current process acts for. While the kernel starts there is none, and that is root. */
u32 current_euid(void);
u32 current_fsuid(void);

/* A copy of the credentials of a task, and new ones for the current process. */
void cred_read(const struct task *t, struct cred *out);
void cred_write(const struct cred *new);

/* Whether the files of the group are for the process, as those of fsgid or another one. */
bool cred_in_group(const struct cred *cred, u32 gid);

/* Whether the current process may see what `t` has in memory and which files it uses. */
bool cred_may_inspect(const struct task *t);

#endif /* CRED_H */
