/*
 * unistd_more.c - functions of unistd.h that are needed less often.
 */
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

extern long sys_brk(void *addr);

int setpgrp(void)
{
    return setpgid(0, 0);
}

int getdtablesize(void)
{
    return (int)sysconf(_SC_OPEN_MAX);
}

int gethostname(char *name, size_t size)
{
    struct utsname system;

    if (uname(&system) < 0)
        return -1;
    if (strlcpy(name, system.nodename, size) < size)
        return 0;
    errno = ENAMETOOLONG;
    return -1;
}

/* There is no list of who is logged in, but the terminal belongs to them. */
int getlogin_r(char *name, size_t size)
{
    struct stat terminal;
    struct passwd user, *result;
    char text[1024];
    int error;

    if (fstat(STDIN_FILENO, &terminal) < 0 || !isatty(STDIN_FILENO))
        return ENOTTY;
    error = getpwuid_r(terminal.st_uid, &user, text, sizeof(text), &result);
    if (!result)
        return error ? error : ENOENT;
    return strlcpy(name, user.pw_name, size) < size ? 0 : ERANGE;
}

char *getlogin(void)
{
    static char name[LOGIN_NAME_MAX];
    int error = getlogin_r(name, sizeof(name));

    if (!error)
        return name;
    errno = error;
    return NULL;
}

void swab(const void *from, void *to, ssize_t n)
{
    const char *s = from;
    char *d = to;

    for (; n > 1; n -= 2, s += 2, d += 2) {
        char first = s[0];

        d[0] = s[1];
        d[1] = first;
    }
}

int brk(void *end)
{
    if ((void *)sys_brk(end) == end)
        return 0;
    errno = ENOMEM;
    return -1;
}

void *sbrk(intptr_t by)
{
    char *now = (char *)sys_brk(NULL);

    return !by || brk(now + by) == 0 ? now : (void *)-1;
}
