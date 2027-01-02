/*
 * syscall.c — the dispatch table. The handlers are in the other files of
 * this folder, one for each subject.
 *
 * Dispatch is a constant array of 288 function pointers. The number is
 * bounds-checked before the table is indexed, and an unpopulated slot returns -ENOSYS, so a caller that guesses a number gets a clean error
 * instead of an indirect call through whatever is in that slot.
 *
 * Argument discipline, which is the whole discipline:
 *
 *   - Nothing dereferences a user pointer. Every access goes through
 *     copy_from_user/copy_to_user, which validate the range and translate
 *     page by page. A handler that needs a struct copies it into a kernel
 *     local first.
 *   - Lengths come from a validated range, not from the caller, and a
 *     structure is only trusted as far as the bytes that were actually
 *     copied.
 *   - A handler that blocks (read, wait4, nanosleep) does so through the
 *     scheduler. When it is resumed it continues from exactly where it was,
 *     because the whole C frame lives on its own kernel stack.
 */
#include <types.h>
#include <klog.h>
#include <panic.h>
#include <gdt.h>
#include <cpu_features.h>
#include <process.h>
#include <syscall.h>
#include <signals.h>
#include "syscalls.h"

KLOG_SUBSYSTEM("syscall");

struct syscall_cpu syscall_cpus[MAX_CPUS];

/* By number. A gap is a null pointer, and therefore -ENOSYS. */
static long (*const syscall_table[SYSCALL_MAX])(struct syscall_regs *) = {
    [SYS_fork] = sc_fork,
    [SYS_execve] = sc_execve,
    [SYS_exit] = sc_exit,
    [SYS_exit_group] = sc_exit_group,
    [SYS_wait4] = sc_wait4,
    [SYS_getpid] = sc_getpid,
    [SYS_getppid] = sc_getppid,
    [SYS_gettid] = sc_gettid,
    [SYS_clone] = sc_clone,
    [SYS_kill] = sc_kill,
    [SYS_getpgid] = sc_getpgid,
    [SYS_setpgid] = sc_setpgid,
    [SYS_setsid] = sc_setsid,
    [SYS_nanosleep] = sc_nanosleep,
    [SYS_clock_gettime] = sc_clock_gettime,
    [SYS_getuid] = sc_getuid,
    [SYS_getgid] = sc_getgid,
    [SYS_arch_prctl] = sc_arch_prctl,
    [SYS_prctl] = sc_prctl,
    [SYS_getresuid] = sc_getresuid,
    [SYS_getresgid] = sc_getresgid,
    [SYS_setuid] = sc_setuid,
    [SYS_setgid] = sc_setgid,
    [SYS_setresuid] = sc_setresuid,
    [SYS_setresgid] = sc_setresgid,
    [SYS_getgroups] = sc_getgroups,
    [SYS_setgroups] = sc_setgroups,
    [SYS_getsid] = sc_getsid,
    [SYS_getrandom] = sc_getrandom,
    [SYS_umask] = sc_umask,
    [SYS_faccessat] = sc_faccessat,
    [SYS_fchmodat] = sc_fchmodat,
    [SYS_fchownat] = sc_fchownat,
    [SYS_init_module] = sc_init_module,
    [SYS_finit_module] = sc_finit_module,
    [SYS_delete_module] = sc_delete_module,
    [SYS_mount] = sc_mount,
    [SYS_umount2] = sc_umount2,
    [SYS_statfs] = sc_statfs,
    [SYS_fstatfs] = sc_fstatfs,
    [SYS_uname] = sc_uname,
    [SYS_sysinfo] = sc_sysinfo,
    [SYS_getrlimit] = sc_getrlimit,
    [SYS_setrlimit] = sc_setrlimit,
    [SYS_rt_sigaction] = sc_rt_sigaction,
    [SYS_rt_sigprocmask] = sc_rt_sigprocmask,
    [SYS_rt_sigreturn] = sc_rt_sigreturn,
    [SYS_rt_sigpending] = sc_rt_sigpending,
    [SYS_set_tid_address] = sc_set_tid_address,
    [SYS_thread_create] = sc_thread_create,
    [SYS_get_tls_size] = sc_get_tls_size,
    [SYS_get_init_cmd] = sc_get_init_cmd,
    [SYS_tkill] = sc_tkill,
    [SYS_sigaltstack] = sc_sigaltstack,
    [SYS_mmap] = sc_mmap,
    [SYS_munmap] = sc_munmap,
    [SYS_mprotect] = sc_mprotect,
    [SYS_brk] = sc_brk,
    [SYS_madvise] = sc_madvise,
    [SYS_get_tls_base] = sc_get_tls_base,
    [SYS_mremap] = sc_mremap,
    [SYS_mlock] = sc_mlock,
    [SYS_munlock] = sc_munlock,
    [SYS_msync] = sc_msync,
    [SYS_open] = sc_open,
    [SYS_close] = sc_close,
    [SYS_read] = sc_read,
    [SYS_write] = sc_write,
    [SYS_lseek] = sc_lseek,
    [SYS_fstat] = sc_fstat,
    [SYS_ioctl] = sc_ioctl,
    [SYS_getdents] = sc_getdents,
    [SYS_dup] = sc_dup,
    [SYS_fcntl] = sc_fcntl,
    [SYS_dup3] = sc_dup3,
    [SYS_poll] = sc_poll,
    [SYS_stat] = sc_stat,
    [SYS_lstat] = sc_lstat,
    [SYS_access] = sc_access,
    [SYS_mkdir] = sc_mkdir,
    [SYS_rmdir] = sc_rmdir,
    [SYS_unlink] = sc_unlink,
    [SYS_rename] = sc_rename,
    [SYS_chdir] = sc_chdir,
    [SYS_getcwd] = sc_getcwd,
    [SYS_link] = sc_link,
    [SYS_symlink] = sc_symlink,
    [SYS_readlink] = sc_readlink,
    [SYS_chmod] = sc_chmod,
    [SYS_chown] = sc_chown,
    [SYS_truncate] = sc_truncate,
    [SYS_ftruncate] = sc_ftruncate,
    [SYS_select] = sc_select,
    [SYS_ppoll] = sc_ppoll,
    [SYS_epoll_create1] = sc_epoll_create1,
    [SYS_epoll_ctl] = sc_epoll_ctl,
    [SYS_epoll_wait] = sc_epoll_wait,
    [SYS_fchmod] = sc_fchmod,
    [SYS_fchown] = sc_fchown,
    [SYS_fchdir] = sc_fchdir,
    [SYS_fstatat] = sc_fstatat,
    [SYS_openat] = sc_openat,
    [SYS_pread] = sc_pread,
    [SYS_pwrite] = sc_pwrite,
    [SYS_readv] = sc_readv,
    [SYS_writev] = sc_writev,
    [SYS_mkdirat] = sc_mkdirat,
    [SYS_unlinkat] = sc_unlinkat,
    [SYS_renameat] = sc_renameat,
    [SYS_preadv] = sc_preadv,
    [SYS_pwritev] = sc_pwritev,
    [SYS_fsync] = sc_fsync,
    [SYS_fdatasync] = sc_fsync,
    [SYS_sync] = sc_sync,
    [SYS_epoll_pwait] = sc_epoll_pwait,
    [SYS_pselect] = sc_pselect,
    [SYS_utimensat] = sc_utimensat,
    [SYS_fallocate] = sc_fallocate,
    [SYS_copy_file_range] = sc_copy_file_range,
    [SYS_sendfile] = sc_sendfile,
    [SYS_pipe] = sc_pipe,
    [SYS_pipe2] = sc_pipe2,
    [SYS_futex] = sc_futex,
    [SYS_audio_write] = sc_audio_write,
    [SYS_audio_stop] = sc_audio_stop,
    [SYS_audio_set_format] = sc_audio_set_format,
    [SYS_rt_sigqueueinfo] = sc_rt_sigqueueinfo,
    [SYS_eventfd2] = sc_eventfd2,
    [SYS_timerfd_create] = sc_timerfd_create,
    [SYS_timerfd_settime] = sc_timerfd_settime,
    [SYS_timerfd_gettime] = sc_timerfd_gettime,
    [SYS_signalfd4] = sc_signalfd4,
    [SYS_waitid] = sc_waitid,
    [SYS_getrusage] = sc_getrusage,
    [SYS_rt_sigsuspend] = sc_rt_sigsuspend,
    [SYS_rt_sigtimedwait] = sc_rt_sigtimedwait,
    [SYS_setitimer] = sc_setitimer,
    [SYS_getitimer] = sc_getitimer,
    [SYS_clock_nanosleep] = sc_clock_nanosleep,
    [SYS_timer_create] = sc_timer_create,
    [SYS_timer_settime] = sc_timer_settime,
    [SYS_timer_gettime] = sc_timer_gettime,
    [SYS_timer_getoverrun] = sc_timer_getoverrun,
    [SYS_timer_delete] = sc_timer_delete,
    [SYS_sched_yield] = sc_sched_yield,
    [SYS_getcpu] = sc_getcpu,
    [SYS_gfx_info] = sc_gfx_info,
    [SYS_gfx_present] = sc_gfx_present,
    [SYS_screen_claim] = sc_screen_claim,
    [SYS_screen_release] = sc_screen_release,
    [SYS_shutdown] = sc_shutdown,
    [SYS_mouse_info] = sc_mouse_info,
    [SYS_kbd_typematic] = sc_kbd_typematic,
    [SYS_kbd_state] = sc_kbd_state,
};

void syscall_set_kernel_stack(void *stack_top)
{
    syscall_cpus[this_cpu_id()].kstack_top = (u64)stack_top;
}

void syscall_abandon_frame(void)
{
    syscall_cpus[this_cpu_id()].ret_to_user = 0;
}

u64 syscall_ret_to_user_get(void)
{
    return syscall_cpus[this_cpu_id()].ret_to_user;
}

void syscall_ret_to_user_set(u64 v)
{
    syscall_cpus[this_cpu_id()].ret_to_user = v;
}

__noreturn void syscall_lost_frame(void)
{
    /*
     * Reaching here means a syscall returned to a frame that was already
     * abandoned — a handler blocked and was never supposed to come back to
     * this point, or the switch-away bookkeeping is wrong. Returning to
     * user mode would execute a user stack frame that no longer exists,
     * so the only safe answer is to stop.
     */
    panic("syscall entry returned to an abandoned frame");
    __builtin_unreachable();
}

struct address_space *syscall_user_mm(void)
{
    struct task *t = current_task();

    return t ? t->mm : NULL;
}

/* ======================================================================= */

long syscall_dispatch(struct syscall_regs *regs)
{
    /*
     * The bound is checked here rather than in the assembly, which keeps
     * the entry path to a straight line and puts the check next to the
     * table it protects. A garbage RAX lands here and leaves as -ENOSYS
     * without ever indexing the table.
     */
    if (!regs)
        return -ENOSYS;

    if (regs->rax >= SYSCALL_MAX) {
        struct task *t = current_task();
        klog(KLOG_WARN, "unknown syscall %llu from pid %u (%s): out of range, returning ENOSYS",
                    (unsigned long long)regs->rax, t ? t->pid : 0, t ? t->comm : "?");
        return -ENOSYS;
    }

    long (*fn)(struct syscall_regs *) = syscall_table[regs->rax];

    if (!fn) {
        struct task *t = current_task();
        klog(KLOG_WARN, "NOT IMPLEMENTED: syscall %llu requested by pid %u (%s), returning ENOSYS",
                    (unsigned long long)regs->rax, t ? t->pid : 0, t ? t->comm : "?");
        return -ENOSYS;
    }

    /*
     * Set ret_to_user = 1 before any early returns. This ensures the
     * invariant that the syscall entry path can rely on ret_to_user being
     * set for any syscall that reaches a handler, rather than depending
     * on the historical absence of early returns.
     */
    syscall_cpus[this_cpu_id()].ret_to_user = 1;

    struct task *t = current_task();

    if (t) {
        usage_enter_kernel(t);

        /*
         * Mirror the same fact on the task. The per-CPU slot is what the
         * entry path reads, but it is this task's attribute, and a context
         * switch has to be able to give it back after some other task has
         * used the CPU in between.
         */
        t->in_syscall_frame = true;

        /*
         * Mark the task as FPU-dirty when it is about to go back to
         * user mode with CR0.TS clear, which is exactly the condition
         * under which the next context switch has to save its x87/SSE
         * image. Doing it here rather than in the switch keeps the
         * save off the common path for kernel threads, which never
         * touch the FPU.
         */
        t->fpu_dirty = (read_cr0() & CR0_TS) == 0;
    }
    /*
     * The return value goes into the register frame first, so that a signal
     * frame built from it saves the value the caller is going to see.
     * rt_sigreturn is the one handler whose return value is not its own: it
     * returns the rax the interrupted code had, and that is what gets stored.
     */
    {
        u64 number = regs->rax;

        regs->rax = (u64)fn(regs);
        signal_deliver_syscall(regs, number);
        if (t)
            usage_leave_kernel(t);
        return (long)regs->rax;
    }
}

void syscall_init(void)
{
    /*
     * STAR carries both selector bases. SYSCALL loads CS from bits 47:32
     * and SS from that plus 8; SYSRET loads CS from bits 63:48 and SS
     * from that plus 8. The +8 and +16 in the SYSRET case are why the
     * user selectors are chosen so that USER_CODE_SELECTOR + 8 is the
     * user data descriptor: the CPU computes the SS selector arithmetically
     * and there is no way to tell it otherwise.
     */
    u64 star = ((u64)USER_CODE_SELECTOR << 48) |
           ((u64)KERNEL_CODE_SELECTOR << 32) | 2ULL;

    /* Bits 0 and 1 of SYSRET are reserved and must read as 1. */
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
    wrmsr(MSR_STAR, star);
    wrmsr(MSR_LSTAR, (u64)syscall_entry);
    /*
     * SFMASK clears interrupt flag, direction flag, alignment check and
     * trap flag on entry. IF because the handler runs with interrupts off
     * and re-enables them deliberately; DF because the ABI does not
     * define the direction on entry and a kernel that assumed one would
     * corrupt its own string operations; AC because an unaligned user
     * access must fault, not be silently fixed up; TF because a stray
     * single-step trap out of a syscall is never what anyone wanted.
     */
    wrmsr(MSR_SFMASK, (1ULL << 9) | (1ULL << 10) | (1ULL << 16) |
                    (1ULL << 8));

    /* A stack to land on before any task exists. */
    syscall_cpus[this_cpu_id()].ret_to_user = 1;
    syscall_set_kernel_stack(task_bootstrap_stack_top());

    klog(KLOG_INFO, "syscall entry installed at %#lx",
            (u64)syscall_entry);
}
