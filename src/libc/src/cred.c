/*
 * cred.c - the users and groups of this process.
 */
#include <errno.h>
#include <grp.h>
#include <sys/types.h>
#include <unistd.h>

extern uid_t sys_getuid(void);
extern gid_t sys_getgid(void);
extern int sys_getresuid(uid_t *real, uid_t *effective, uid_t *saved);
extern int sys_getresgid(gid_t *real, gid_t *effective, gid_t *saved);
extern int sys_setuid(uid_t uid);
extern int sys_setgid(gid_t gid);
extern int sys_setresuid(uid_t real, uid_t effective, uid_t saved);
extern int sys_setresgid(gid_t real, gid_t effective, gid_t saved);
extern int sys_setfsuid(uid_t uid);
extern int sys_setfsgid(gid_t gid);
extern int sys_getgroups(int size, gid_t *list);
extern int sys_setgroups(size_t count, const gid_t *list);

#define SAME ((uid_t)-1)

uid_t getuid(void)
{
    return sys_getuid();
}

gid_t getgid(void)
{
    return sys_getgid();
}

uid_t geteuid(void)
{
    uid_t real, effective = SAME, saved;

    sys_getresuid(&real, &effective, &saved);
    return effective;
}

gid_t getegid(void)
{
    gid_t real, effective = SAME, saved;

    sys_getresgid(&real, &effective, &saved);
    return effective;
}

int getresuid(uid_t *real, uid_t *effective, uid_t *saved)
{
    return sys_getresuid(real, effective, saved);
}

int getresgid(gid_t *real, gid_t *effective, gid_t *saved)
{
    return sys_getresgid(real, effective, saved);
}

int setuid(uid_t uid)
{
    return sys_setuid(uid);
}

int setgid(gid_t gid)
{
    return sys_setgid(gid);
}

int setresuid(uid_t real, uid_t effective, uid_t saved)
{
    return sys_setresuid(real, effective, saved);
}

int setresgid(gid_t real, gid_t effective, gid_t saved)
{
    return sys_setresgid(real, effective, saved);
}

int setfsuid(uid_t uid)
{
    return sys_setfsuid(uid);
}

int setfsgid(gid_t gid)
{
    return sys_setfsgid(gid);
}

static int not_an_id(void)
{
    errno = EINVAL;
    return -1;
}

int seteuid(uid_t uid)
{
    return uid == SAME ? not_an_id() : setresuid(SAME, uid, SAME);
}

int setegid(gid_t gid)
{
    return gid == SAME ? not_an_id() : setresgid(SAME, gid, SAME);
}

/* The way back is closed if the real id changes, or the effective one to something else than
 * the real one was. */
int setreuid(uid_t real, uid_t effective)
{
    uid_t now = effective != SAME ? effective : geteuid();

    return setresuid(real, effective,
                     real != SAME || (effective != SAME && effective != getuid()) ? now : SAME);
}

int setregid(gid_t real, gid_t effective)
{
    gid_t now = effective != SAME ? effective : getegid();

    return setresgid(real, effective,
                     real != SAME || (effective != SAME && effective != getgid()) ? now : SAME);
}

int getgroups(int size, gid_t *list)
{
    return sys_getgroups(size, list);
}

int setgroups(size_t count, const gid_t *list)
{
    return sys_setgroups(count, list);
}
