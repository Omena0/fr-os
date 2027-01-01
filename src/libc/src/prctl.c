/*
 * prctl.c - prctl(2), which takes as many arguments as its option needs.
 */
#include <stdarg.h>
#include <sys/prctl.h>

extern int sys_prctl(int option, unsigned long arg2, unsigned long arg3,
                     unsigned long arg4, unsigned long arg5);

int prctl(int option, ...)
{
    unsigned long arg[4] = { 0 };
    /* Arguments that the caller left out are garbage here, so do not pass them on. */
    int count = option == PR_SET_NO_NEW_PRIVS || option == PR_GET_NO_NEW_PRIVS ? 4 : 1;
    va_list ap;

    va_start(ap, option);
    for (int i = 0; i < count; i++)
        arg[i] = va_arg(ap, unsigned long);
    va_end(ap);
    return sys_prctl(option, arg[0], arg[1], arg[2], arg[3]);
}
