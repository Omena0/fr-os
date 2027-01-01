/*
 * sigjmp.c - the part of sigsetjmp(3) that is about signals.
 */
#include <setjmp.h>

int __setjmp_save_mask(sigjmp_buf env)
{
    sigprocmask(SIG_SETMASK, NULL, &env->mask);
    return 0;
}

void siglongjmp(sigjmp_buf env, int value)
{
    if (env->has_mask)
        sigprocmask(SIG_SETMASK, &env->mask, NULL);
    longjmp(env, value);
}
