/*
 * sched.c - giving up the CPU, and futexes.
 */
#include <types.h>
#include <sched.h>
#include <process.h>
#include <syscall.h>
#include <futex.h>
#include <ktime.h>
#include <mm.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "syscalls.h"

long sc_sched_yield(struct syscall_regs *r)
{
    UNUSED(r);
    sched_yield();
    return 0;
}

long sc_getcpu(struct syscall_regs *r)
{
    /* The ABI is `struct { u32 cpu; u32 node; }`, so cpu is the low
     * half. */
    u64 pair = (u64)0 << 32 | (u32)sched_task_cpu(caller());

    if (!user_range_ok(syscall_user_mm(), arg0(r), sizeof(pair)))
        return -EFAULT;
    return copy_to_user(arg0(r), &pair, sizeof(pair)) < 0 ? -EFAULT : 0;
}

/* The time limit of a wait, which is a time from now or one of a clock. */
static long futex_deadline(u64 utimespec, bool absolute, int clock, u64 *deadline)
{
    struct timespec ts;
    u64 ns;

    *deadline = WAIT_FOREVER;
    if (!utimespec)
        return 0;
    if (copy_from_user(&ts, utimespec, sizeof(ts)) < 0)
        return -EFAULT;
    if (!timespec_to_ns(&ts, &ns))
        return -EINVAL;
    *deadline = absolute ? clock_to_mono(clock, ns) : ktime_deadline(ns);
    return 0;
}

long sc_futex(struct syscall_regs *r)
{
    u32 flags = (u32)arg1(r) & (FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
    u32 op = (u32)arg1(r) & ~flags, value = (u32)arg2(r), value3 = (u32)arg5(r);
    bool realtime = flags & FUTEX_CLOCK_REALTIME;
    u64 deadline;
    long rc;

    if (realtime && op != FUTEX_WAIT_BITSET)
        return -ENOSYS;
    switch (op) {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET:
        rc = futex_deadline(arg3(r), op == FUTEX_WAIT_BITSET,
                            realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC, &deadline);
        if (rc < 0)
            return rc;
        return futex_wait(arg0(r), value, deadline,
                          op == FUTEX_WAIT ? FUTEX_BITSET_MATCH_ANY : value3);
    case FUTEX_WAKE:
        return futex_wake(arg0(r), value, FUTEX_BITSET_MATCH_ANY);
    case FUTEX_WAKE_BITSET:
        return futex_wake(arg0(r), value, value3);
    case FUTEX_REQUEUE:
    case FUTEX_CMP_REQUEUE:
        /* They are signed numbers in Linux. */
        if ((s32)value < 0 || (s32)arg3(r) < 0)
            return -EINVAL;
        return futex_requeue(arg0(r), value, (u32)arg3(r), arg4(r),
                             op == FUTEX_CMP_REQUEUE ? &value3 : NULL);
    default:
        return -ENOSYS;
    }
}

long sc_set_robust_list(struct syscall_regs *r)
{
    if (arg1(r) != sizeof(struct robust_list_head))
        return -EINVAL;
    caller()->robust_list = arg0(r);
    return 0;
}

/* Only of the calling thread, as nothing needs more. */
long sc_get_robust_list(struct syscall_regs *r)
{
    u64 size = sizeof(struct robust_list_head);

    if (arg0(r) && arg0(r) != caller()->tid)
        return -EPERM;
    if (copy_to_user(arg1(r), &caller()->robust_list, sizeof(u64)) < 0 ||
        copy_to_user(arg2(r), &size, sizeof(size)) < 0)
        return -EFAULT;
    return 0;
}
