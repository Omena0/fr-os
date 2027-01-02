/*
 * cred.c - users, groups, and the permissions of new files.
 */
#include <fs_context.h>
#include <types.h>
#include <cred.h>
#include <kstring.h>
#include <process.h>
#include <signals.h>
#include <syscall.h>
#include <uapi/errno.h>
#include "syscalls.h"

#define NO_ID ((u32)-1)         /* leave it as it is */

static struct cred mine(void)
{
    struct cred cred;

    cred_read(caller(), &cred);
    return cred;
}

static long put_ids(struct syscall_regs *r, u32 real, u32 effective, u32 saved)
{
    if (copy_to_user(arg0(r), &real, sizeof(real)) < 0 ||
        copy_to_user(arg1(r), &effective, sizeof(effective)) < 0 ||
        copy_to_user(arg2(r), &saved, sizeof(saved)) < 0)
        return -EFAULT;
    return 0;
}

long sc_getuid(struct syscall_regs *r)
{
    UNUSED(r);
    return (long)mine().uid;
}

long sc_getgid(struct syscall_regs *r)
{
    UNUSED(r);
    return (long)mine().gid;
}

long sc_getresuid(struct syscall_regs *r)
{
    struct cred cred = mine();

    return put_ids(r, cred.uid, cred.euid, cred.suid);
}

long sc_getresgid(struct syscall_regs *r)
{
    struct cred cred = mine();

    return put_ids(r, cred.gid, cred.egid, cred.sgid);
}

/* setuid(2) and setgid(2): whoever may, becomes somebody else for good. Others can only
 * change between who they are and who they were. */
static long set_one(u32 id, bool privileged, u32 *real, u32 *effective, u32 *saved)
{
    if (id == NO_ID)
        return -EINVAL;
    if (privileged)
        *real = *saved = id;
    else if (id != *real && id != *saved)
        return -EPERM;
    *effective = id;
    return 0;
}

static long set_three(const u32 ids[3], bool privileged, u32 *real, u32 *effective,
                      u32 *saved)
{
    for (int i = 0; i < 3; i++)
        if (!privileged && ids[i] != NO_ID && ids[i] != *real && ids[i] != *effective &&
            ids[i] != *saved)
            return -EPERM;
    if (ids[0] != NO_ID)
        *real = ids[0];
    if (ids[1] != NO_ID)
        *effective = ids[1];
    if (ids[2] != NO_ID)
        *saved = ids[2];
    return 0;
}

enum kind { USERS, GROUPS };

/* A new effective id is also the one for files. */
static long finish(long rc, struct cred *cred, enum kind kind)
{
    if (kind == USERS)
        cred->fsuid = cred->euid;
    else
        cred->fsgid = cred->egid;
    if (rc == 0)
        cred_write(cred);
    return rc;
}

/* setfsuid(2) and setfsgid(2) return what it was before, whether they have changed it or not. */
static long set_for_files(u32 id, bool privileged, const u32 others[3], u32 *now,
                          const struct cred *cred)
{
    u32 before = *now;

    if (id != NO_ID && id != before &&
        (privileged || id == others[0] || id == others[1] || id == others[2])) {
        *now = id;
        cred_write(cred);
    }
    return (long)before;
}

long sc_setfsuid(struct syscall_regs *r)
{
    struct cred cred = mine();
    const u32 others[3] = { cred.uid, cred.euid, cred.suid };

    return set_for_files((u32)arg0(r), capable(CAP_SETUID), others, &cred.fsuid, &cred);
}

long sc_setfsgid(struct syscall_regs *r)
{
    struct cred cred = mine();
    const u32 others[3] = { cred.gid, cred.egid, cred.sgid };

    return set_for_files((u32)arg0(r), capable(CAP_SETGID), others, &cred.fsgid, &cred);
}

long sc_setuid(struct syscall_regs *r)
{
    struct cred cred = mine();

    return finish(set_one((u32)arg0(r), capable(CAP_SETUID), &cred.uid, &cred.euid,
                          &cred.suid), &cred, USERS);
}

long sc_setgid(struct syscall_regs *r)
{
    struct cred cred = mine();

    return finish(set_one((u32)arg0(r), capable(CAP_SETGID), &cred.gid, &cred.egid,
                          &cred.sgid), &cred, GROUPS);
}

long sc_setresuid(struct syscall_regs *r)
{
    const u32 ids[3] = { (u32)arg0(r), (u32)arg1(r), (u32)arg2(r) };
    struct cred cred = mine();

    return finish(set_three(ids, capable(CAP_SETUID), &cred.uid, &cred.euid, &cred.suid),
                  &cred, USERS);
}

long sc_setresgid(struct syscall_regs *r)
{
    const u32 ids[3] = { (u32)arg0(r), (u32)arg1(r), (u32)arg2(r) };
    struct cred cred = mine();

    return finish(set_three(ids, capable(CAP_SETGID), &cred.gid, &cred.egid, &cred.sgid),
                  &cred, GROUPS);
}

/* getgroups(size, list): with size 0, only how many there are. */
long sc_getgroups(struct syscall_regs *r)
{
    int size = (int)(s32)arg0(r);
    struct cred cred = mine();

    if (size < 0 || (size && (u32)size < cred.group_count))
        return -EINVAL;
    if (size && copy_to_user(arg1(r), cred.groups, cred.group_count * sizeof(u32)) < 0)
        return -EFAULT;
    return (long)cred.group_count;
}

long sc_setgroups(struct syscall_regs *r)
{
    struct cred cred = mine();
    u64 count = arg0(r);

    if (!capable(CAP_SETGID))
        return -EPERM;
    if (count > NGROUPS_MAX)
        return -EINVAL;
    if (count && copy_from_user(cred.groups, arg1(r), count * sizeof(u32)) < 0)
        return -EFAULT;
    cred.group_count = (u32)count;
    cred_write(&cred);
    return 0;
}

long sc_umask(struct syscall_regs *r)
{
    return (long)__atomic_exchange_n(&caller()->fs->umask, (u32)arg0(r) & 0777,
                                     __ATOMIC_RELAXED);
}
