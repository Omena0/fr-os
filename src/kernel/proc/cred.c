/*
 * cred.c - the credentials of processes. See cred.h.
 */
#include <cred.h>
#include <signals.h>
#include <spinlock.h>
#include <task.h>

/* So that nobody sees half of a change, for example groups without their count. */
static spinlock_t cred_lock = SPINLOCK_INIT;

u32 current_euid(void)
{
    const struct task *t = current_task();

    return t ? t->process->cred.euid : 0;
}

u32 current_fsuid(void)
{
    const struct task *t = current_task();

    return t ? t->process->cred.fsuid : 0;
}

bool capable(enum capability what)
{
    switch (what) {
    case CAP_CHOWN:
    case CAP_DAC_OVERRIDE:
    case CAP_FOWNER:
    case CAP_FSETID:
    case CAP_MKNOD:
        return current_fsuid() == 0;
    default:
        return current_euid() == 0;
    }
}

void cred_read(const struct task *t, struct cred *out)
{
    u64 flags;

    if (!t) {
        *out = (struct cred){ 0 };
        return;
    }
    flags = spinlock_irqsave(&cred_lock);
    *out = t->process->cred;
    spinlock_unlock_irqrestore(&cred_lock, flags);
}

void cred_write(const struct cred *new)
{
    struct sig_process *process = current_task()->process;
    u64 flags = spinlock_irqsave(&cred_lock);

    /* Somebody else's process must not be told when to get a signal. */
    if (process->cred.euid != new->euid || process->cred.egid != new->egid ||
        process->cred.fsuid != new->fsuid || process->cred.fsgid != new->fsgid)
        process->parent_death_signal = 0;
    process->cred = *new;
    spinlock_unlock_irqrestore(&cred_lock, flags);
}

bool cred_in_group(const struct cred *cred, u32 gid)
{
    if (cred->fsgid == gid)
        return true;
    for (u32 i = 0; i < cred->group_count; i++)
        if (cred->groups[i] == gid)
            return true;
    return false;
}

bool cred_may_inspect(const struct task *t)
{
    u32 uid = current_euid();
    struct cred other;

    if (t->process == current_task()->process || capable(CAP_SYS_PTRACE))
        return true;
    cred_read(t, &other);
    return other.uid == uid && other.euid == uid && other.suid == uid;
}
