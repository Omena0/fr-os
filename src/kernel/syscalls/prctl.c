/*
 * prctl.c - prctl(2): settings of a process that have no call of their own.
 */
#include <types.h>
#include <kstring.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <uapi/prctl.h>
#include "syscalls.h"

static long set_name(struct task *t, u64 user)
{
    char name[TASK_COMM_LEN];
    long rc = copy_string_from_user(name, user, sizeof(name));

    if (rc < 0 && rc != -ENAMETOOLONG)      /* that one has cut the name */
        return rc;
    memcpy(t->comm, name, sizeof(name));
    return 0;
}

static long get_name(const struct task *t, u64 user)
{
    char name[TASK_COMM_LEN] = { 0 };

    strlcpy(name, t->comm, sizeof(name));
    return copy_to_user(user, name, sizeof(name)) < 0 ? -EFAULT : 0;
}

static long put_int(u64 user, int value)
{
    return copy_to_user(user, &value, sizeof(value)) < 0 ? -EFAULT : 0;
}

long sc_prctl(struct syscall_regs *r)
{
    struct task *t = caller();
    u64 value = arg1(r);
    bool rest = arg2(r) || arg3(r) || arg4(r);

    if (!t)
        return -ESRCH;

    switch ((int)arg0(r)) {
    case PR_SET_NAME:
        return set_name(t, value);
    case PR_GET_NAME:
        return get_name(t, value);

    case PR_SET_PDEATHSIG:
        if (value >= NSIG)
            return -EINVAL;
        __atomic_store_n(&t->process->parent_death_signal, (int)value, __ATOMIC_RELEASE);
        return 0;
    case PR_GET_PDEATHSIG:
        return put_int(value, t->process->parent_death_signal);

    case PR_SET_CHILD_SUBREAPER:
        __atomic_store_n(&t->process->child_subreaper, value != 0, __ATOMIC_RELEASE);
        return 0;
    case PR_GET_CHILD_SUBREAPER:
        return put_int(value, t->process->child_subreaper);

    case PR_SET_NO_NEW_PRIVS:
        if (value != 1 || rest)
            return -EINVAL;
        t->no_new_privs = true;
        return 0;
    case PR_GET_NO_NEW_PRIVS:
        return value || rest ? -EINVAL : t->no_new_privs;

    default:
        return -EINVAL;
    }
}
