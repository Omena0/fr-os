/*
 * sched.c - giving up the CPU, and waiting for a futex.
 */
#include <types.h>
#include <sched.h>
#include <process.h>
#include <syscall.h>
#include <futex.h>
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

long sc_futex(struct syscall_regs *r)
{
    u64 raw_op = arg1(r);
    u64 op = raw_op & 0x7f;

    if (raw_op & ~(0x7fULL | FUTEX_PRIVATE_FLAG))
        return -ENOSYS;
    /* There are no timeouts yet. For other operations the argument means nothing. */
    if (op == FUTEX_WAIT && arg3(r))
        return -ENOSYS;
    if (op == FUTEX_WAIT)
        return futex_wait_user(arg0(r), (u32)arg2(r));
    if (op == FUTEX_WAKE)
        return futex_wake_user(arg0(r), (u32)arg2(r));
    return -ENOSYS;
}
