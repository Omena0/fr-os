/*
 * signal.c - signals. proc/signal.c does the work.
 */
#include <types.h>
#include <process.h>
#include <syscall.h>
#include <signals.h>
#include "syscalls.h"

/*
 * Resource limits are stored per task and inherited across fork. They are
 * reported and validated, but nothing enforces them yet: a process can read
 * and lower its limits, which is what shells and configure scripts need.
 */
long sc_rt_sigaction(struct syscall_regs *r)
{
    return sys_rt_sigaction((int)(s32)arg0(r), arg1(r), arg2(r), arg3(r));
}

long sc_rt_sigprocmask(struct syscall_regs *r)
{
    return sys_rt_sigprocmask((int)(s32)arg0(r), arg1(r), arg2(r), arg3(r));
}

long sc_rt_sigpending(struct syscall_regs *r)
{
    return sys_rt_sigpending(arg0(r), arg1(r));
}

long sc_rt_sigsuspend(struct syscall_regs *r)
{
    return sys_rt_sigsuspend(arg0(r), arg1(r));
}

long sc_rt_sigreturn(struct syscall_regs *r)
{
    return sys_rt_sigreturn(r);
}

long sc_rt_sigqueueinfo(struct syscall_regs *r)
{
    return sys_rt_sigqueueinfo((s64)arg0(r), (s64)arg1(r),
                               (const struct siginfo_t *)arg2(r));
}

long sc_sigaltstack(struct syscall_regs *r)
{
    return sys_sigaltstack((const struct sigaltstack *)arg0(r),
                           (const struct sigaltstack *)arg1(r));
}

long sc_kill(struct syscall_regs *r)
{
    return sys_kill((s64)arg0(r), (s64)arg1(r));
}

long sc_tkill(struct syscall_regs *r)
{
    return sys_tkill((s64)arg0(r), (s64)arg1(r));
}
