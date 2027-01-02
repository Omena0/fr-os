/*
 * syscalls.h - the system calls of this folder, for the table in syscall.c.
 */
#ifndef SYSCALLS_H
#define SYSCALLS_H

#include <task.h>

struct syscall_regs;

/* The task that made the system call. */
static inline struct task *caller(void)
{
    return current_task();
}

/* path.c: copy a path, which goes back with path_free(). Returns 0 or an error, which is
 * -ENAMETOOLONG for one with more than VFS_PATH_MAX - 1 bytes. */
long path_from_user(u64 user, char **out);
void path_free(char *path);

/* io.c: 0 if the descriptor was opened for that and the file can do it,
 * or else a negative errno. */
long file_may_transfer(const struct file *f, bool write);

/* process.c */
__noreturn long sc_exit(struct syscall_regs *r);
__noreturn long sc_exit_group(struct syscall_regs *r);
long sc_getpid(struct syscall_regs *r);
long sc_getppid(struct syscall_regs *r);
long sc_gettid(struct syscall_regs *r);
long sc_set_tid_address(struct syscall_regs *r);
long sc_fork(struct syscall_regs *r);
long sc_execve(struct syscall_regs *r);
long sc_wait4(struct syscall_regs *r);
long sc_waitid(struct syscall_regs *r);
long sc_getrusage(struct syscall_regs *r);
long sc_clone(struct syscall_regs *r);
long sc_clone3(struct syscall_regs *r);
long sc_pidfd_open(struct syscall_regs *r);
long sc_pidfd_send_signal(struct syscall_regs *r);
long sc_pidfd_getfd(struct syscall_regs *r);
long sc_thread_create(struct syscall_regs *r);
long sc_getpgid(struct syscall_regs *r);
long sc_setpgid(struct syscall_regs *r);
long sc_setsid(struct syscall_regs *r);
long sc_getsid(struct syscall_regs *r);
long sc_getrlimit(struct syscall_regs *r);
long sc_setrlimit(struct syscall_regs *r);
long sc_prlimit(struct syscall_regs *r);
long sc_get_init_cmd(struct syscall_regs *r);

/* cred.c */
long sc_getuid(struct syscall_regs *r);
long sc_getgid(struct syscall_regs *r);
long sc_getresuid(struct syscall_regs *r);
long sc_getresgid(struct syscall_regs *r);
long sc_setuid(struct syscall_regs *r);
long sc_setgid(struct syscall_regs *r);
long sc_setresuid(struct syscall_regs *r);
long sc_setresgid(struct syscall_regs *r);
long sc_setfsuid(struct syscall_regs *r);
long sc_setfsgid(struct syscall_regs *r);
long sc_getgroups(struct syscall_regs *r);
long sc_setgroups(struct syscall_regs *r);
long sc_umask(struct syscall_regs *r);

/* tls.c */
long sc_arch_prctl(struct syscall_regs *r);

/* mount.c */
long sc_mount(struct syscall_regs *r);
long sc_umount2(struct syscall_regs *r);
long sc_statfs(struct syscall_regs *r);
long sc_fstatfs(struct syscall_regs *r);

/* prctl.c */
long sc_prctl(struct syscall_regs *r);

/* signal.c */
long sc_rt_sigaction(struct syscall_regs *r);
long sc_rt_sigprocmask(struct syscall_regs *r);
long sc_rt_sigpending(struct syscall_regs *r);
long sc_rt_sigsuspend(struct syscall_regs *r);
long sc_rt_sigreturn(struct syscall_regs *r);
long sc_rt_sigqueueinfo(struct syscall_regs *r);
long sc_sigaltstack(struct syscall_regs *r);
long sc_kill(struct syscall_regs *r);
long sc_tkill(struct syscall_regs *r);

/* sched.c */
long sc_sched_yield(struct syscall_regs *r);
long sc_getcpu(struct syscall_regs *r);
long sc_futex(struct syscall_regs *r);
long sc_set_robust_list(struct syscall_regs *r);
long sc_get_robust_list(struct syscall_regs *r);

/* system.c */
long sc_uname(struct syscall_regs *r);
long sc_sysinfo(struct syscall_regs *r);
long sc_shutdown(struct syscall_regs *r);
long sc_getrandom(struct syscall_regs *r);

/* devices.c */
long sc_screen_claim(struct syscall_regs *r);
long sc_screen_release(struct syscall_regs *r);
long sc_gfx_info(struct syscall_regs *r);
long sc_gfx_present(struct syscall_regs *r);
long sc_kbd_state(struct syscall_regs *r);
long sc_kbd_typematic(struct syscall_regs *r);
long sc_mouse_info(struct syscall_regs *r);
long sc_audio_write(struct syscall_regs *r);
long sc_audio_stop(struct syscall_regs *r);
long sc_audio_set_format(struct syscall_regs *r);

/* fd.c */
long sc_open(struct syscall_regs *r);
long sc_openat(struct syscall_regs *r);
long sc_close(struct syscall_regs *r);
long sc_dup(struct syscall_regs *r);
long sc_dup3(struct syscall_regs *r);
long sc_fcntl(struct syscall_regs *r);
long sc_ioctl(struct syscall_regs *r);

/* io.c */
long sc_read(struct syscall_regs *r);
long sc_write(struct syscall_regs *r);
long sc_readv(struct syscall_regs *r);
long sc_writev(struct syscall_regs *r);
long sc_preadv(struct syscall_regs *r);
long sc_pwritev(struct syscall_regs *r);
long sc_pread(struct syscall_regs *r);
long sc_pwrite(struct syscall_regs *r);
long sc_lseek(struct syscall_regs *r);
long sc_getdents(struct syscall_regs *r);
long sc_fsync(struct syscall_regs *r);
long sc_sync(struct syscall_regs *r);

/* path.c */
long sc_fstat(struct syscall_regs *r);
long sc_stat(struct syscall_regs *r);
long sc_lstat(struct syscall_regs *r);
long sc_fstatat(struct syscall_regs *r);
long sc_access(struct syscall_regs *r);
long sc_faccessat(struct syscall_regs *r);
long sc_chdir(struct syscall_regs *r);
long sc_fchdir(struct syscall_regs *r);
long sc_getcwd(struct syscall_regs *r);
long sc_mkdir(struct syscall_regs *r);
long sc_mkdirat(struct syscall_regs *r);
long sc_mknodat(struct syscall_regs *r);
long sc_rmdir(struct syscall_regs *r);
long sc_unlink(struct syscall_regs *r);
long sc_unlinkat(struct syscall_regs *r);
long sc_rename(struct syscall_regs *r);
long sc_renameat(struct syscall_regs *r);
long sc_symlink(struct syscall_regs *r);
long sc_link(struct syscall_regs *r);
long sc_readlink(struct syscall_regs *r);
long sc_chmod(struct syscall_regs *r);
long sc_fchmodat(struct syscall_regs *r);
long sc_fchownat(struct syscall_regs *r);
long sc_fchmod(struct syscall_regs *r);
long sc_chown(struct syscall_regs *r);
long sc_fchown(struct syscall_regs *r);
long sc_utimensat(struct syscall_regs *r);
long sc_fallocate(struct syscall_regs *r);
long sc_copy_file_range(struct syscall_regs *r);
long sc_sendfile(struct syscall_regs *r);
long sc_truncate(struct syscall_regs *r);
long sc_ftruncate(struct syscall_regs *r);

/* memory.c */
long sc_brk(struct syscall_regs *r);
long sc_mmap(struct syscall_regs *r);
long sc_munmap(struct syscall_regs *r);
long sc_mprotect(struct syscall_regs *r);
long sc_mremap(struct syscall_regs *r);
long sc_mlock(struct syscall_regs *r);
long sc_munlock(struct syscall_regs *r);
long sc_msync(struct syscall_regs *r);
long sc_madvise(struct syscall_regs *r);

/* poll.c */
long sc_poll(struct syscall_regs *r);
long sc_ppoll(struct syscall_regs *r);
long sc_select(struct syscall_regs *r);
long sc_pselect(struct syscall_regs *r);

/* epoll.c */
long sc_epoll_create1(struct syscall_regs *r);
long sc_epoll_ctl(struct syscall_regs *r);
long sc_epoll_wait(struct syscall_regs *r);
long sc_epoll_pwait(struct syscall_regs *r);

/* pipe.c */
long sc_pipe(struct syscall_regs *r);
long sc_pipe2(struct syscall_regs *r);

/* eventfd.c */
long sc_eventfd2(struct syscall_regs *r);

/* timerfd.c */
long sc_timerfd_create(struct syscall_regs *r);
long sc_clock_settime(struct syscall_regs *r);
long sc_clock_adjtime(struct syscall_regs *r);
long sc_timerfd_settime(struct syscall_regs *r);
long sc_timerfd_gettime(struct syscall_regs *r);

/* signalfd.c */
long sc_signalfd4(struct syscall_regs *r);
long sc_rt_sigtimedwait(struct syscall_regs *r);

/* clock.c */
long sc_clock_gettime(struct syscall_regs *r);
long sc_nanosleep(struct syscall_regs *r);
long sc_clock_nanosleep(struct syscall_regs *r);

/* process_timers.c */
long sc_setitimer(struct syscall_regs *r);
long sc_getitimer(struct syscall_regs *r);
long sc_timer_create(struct syscall_regs *r);
long sc_timer_settime(struct syscall_regs *r);
long sc_timer_gettime(struct syscall_regs *r);
long sc_timer_getoverrun(struct syscall_regs *r);
long sc_timer_delete(struct syscall_regs *r);

/* modules.c */
long sc_init_module(struct syscall_regs *r);
long sc_finit_module(struct syscall_regs *r);
long sc_delete_module(struct syscall_regs *r);

#endif /* SYSCALLS_H */
