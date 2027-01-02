/*
 * futex.c - sleeping until a word changes. See thread.h.
 */
#include <errno.h>
#include <limits.h>
#include "thread.h"

static int operation(clockid_t clock)
{
    return (int)(FUTEX_WAIT_BITSET | (clock == CLOCK_REALTIME ? FUTEX_CLOCK_REALTIME : 0));
}

int __futex_wait(volatile uint32_t *word, uint32_t expected, clockid_t clock,
                 const struct timespec *until)
{
    return (int)-__syscall6(SYS_futex, (long)word, operation(clock), (long)expected,
                            (long)until, 0, (long)FUTEX_BITSET_MATCH_ANY);
}

int __futex_wait_cancel(volatile uint32_t *word, uint32_t expected, clockid_t clock,
                        const struct timespec *until)
{
    return (int)-__syscall_point_raw(SYS_futex, (long)word, operation(clock), (long)expected,
                                     (long)until, 0, (long)FUTEX_BITSET_MATCH_ANY);
}

void __futex_wake(volatile uint32_t *word, int count)
{
    __syscall3(SYS_futex, (long)word, FUTEX_WAKE, count);
}
