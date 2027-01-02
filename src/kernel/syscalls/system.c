/*
 * system.c - the system as a whole.
 */
#include <types.h>
#include <cred.h>
#include <kstring.h>
#include <process.h>
#include <ktime.h>
#include <load.h>
#include <random.h>
#include <sched.h>
#include <signals.h>
#include <syscall.h>
#include <version.h>
#include <vfs.h>
#include "syscalls.h"

long sc_uname(struct syscall_regs *r)
{
    struct utsname u;

    if (!arg0(r))
        return -EFAULT;

    memset(&u, 0, sizeof(u));
    strlcpy(u.sysname, FR_PROJECT_NAME, sizeof(u.sysname));
    strlcpy(u.nodename, "fr-os", sizeof(u.nodename));
    strlcpy(u.release, KERNEL_VERSION, sizeof(u.release));
    strlcpy(u.version, KERNEL_BUILD_STAMP, sizeof(u.version));
    strlcpy(u.machine, "x86_64", sizeof(u.machine));
    strlcpy(u.domainname, "", sizeof(u.domainname));

    return copy_to_user(arg0(r), &u, sizeof(u)) < 0 ? -EFAULT : 0;
}

static int count_process(struct task *t, void *arg)
{
    *(u32 *)arg += t->mm && t->pid == t->tgid;
    return 0;
}

long sc_sysinfo(struct syscall_regs *r)
{
    struct sysinfo si;
    u32 processes = 0;

    if (!arg0(r))
        return -EFAULT;

    memset(&si, 0, sizeof(si));
    si.uptime = ktime_mono_ns() / 1000000000ULL;
    si.totalram = (u64)pmm_total_bytes();
    si.freeram = (u64)pmm_free_bytes();
    si.mem_unit = 1;
    task_for_each(count_process, &processes);
    si.procs = (u16)MIN(processes, 0xffffu);
    for (unsigned int i = 0; i < LOAD_AVERAGES; i++)
        si.loads[i] = load_average(i);

    return copy_to_user(arg0(r), &si, sizeof(si)) < 0 ? -EFAULT : 0;
}

long sc_shutdown(struct syscall_regs *r)
{
    uint16_t fn = (uint16_t)(s16)arg0(r);

    if (!capable(CAP_SYS_BOOT))
        return -EPERM;
    switch (fn) {
    case 0: /* Shutdown: pulse the reset register; QEMU exits with -no-reboot. */
        vfs_stop();
        outb(0xCF9, 0x06);
        break;
    case 1: /* Halt: HLT loop forever. */
        vfs_stop();
        for (;;)
            __asm__ __volatile__("hlt" ::: "memory");
        break;
    default:
        return -EINVAL;
    }
    return 0;
}

/* getrandom(buf, size, flags): like a read of /dev/urandom, without a file. */
long sc_getrandom(struct syscall_regs *r)
{
    u64 to = arg0(r), size = MIN(arg1(r), (u64)INT32_MAX), done = 0;
    u8 part[256];

    if (arg2(r) & ~(u64)(GRND_NONBLOCK | GRND_RANDOM))
        return -EINVAL;
    while (done < size) {
        size_t n = MIN(size - done, sizeof(part));

        random_bytes(part, n);
        if (copy_to_user(to + done, part, n) < 0)
            return done ? (long)done : -EFAULT;
        done += n;
        if (signal_interrupted())
            break;
    }
    return (long)done;
}
