/*
 * syscall.c — libc's syscall wrappers.
 *
 * Every wrapper here is a thin shim over the assembly trampolines in
 * syscall.S. The shim's only job is to translate the kernel's negative-errno
 * convention into the libc convention: a negative return becomes a positive
 * errno stored in the thread-local __errno, and the wrapper returns -1.
 *
 * Functions that return a value (read, write, mmap) return it directly on
 * success; functions that return a fd (open) or a status likewise. brk and
 * munmap return the kernel's value verbatim because the caller must
 * distinguish "new break" from "old break on failure" and "0" from "error".
 */
#include <errno.h>
#include <stdarg.h>
#include <sys/types.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <uapi/sysinfo.h>
#include <uapi/signal.h>
#include <uapi/mount.h>
#include <fcntl.h>
#include <stdarg.h>
#include <time.h>
#include <uapi/timex.h>
#include <unistd.h>
#include "thread_impl.h"

extern long __syscall0(long number);
extern long __syscall1(long number, long a1);
extern long __syscall2(long number, long a1, long a2);
extern long __syscall3(long number, long a1, long a2, long a3);
extern long __syscall4(long number, long a1, long a2, long a3, long a4);
extern long __syscall5(long number, long a1, long a2, long a3, long a4, long a5);
extern long __syscall6(long number, long a1, long a2, long a3, long a4, long a5,
               long a6);

/*
 * Convert a kernel return into a libc return.
 *
 * sys_brk is the one wrapper that does not come through here: brk(0) reports
 * the current break and brk(addr) reports the *old* break on failure, so the
 * caller has to see the raw value to tell those apart from "0" and from an
 * error.
 */
static long check0(long ret)
{
    if (ret < 0) {
        __errno = (int)(-ret);
        return -1;
    }
    return ret;
}

int sys_write(int fd, const void *buf, size_t count)
{
    return (int)check0(__syscall_point(SYS_write, fd, (long)buf, (long)count, 0, 0, 0));
}

int sys_pread(int fd, void *buf, size_t count, long offset)
{
    return (int)check0(__syscall_point(SYS_pread, fd, (long)buf, (long)count,
                                  offset, 0, 0));
}

int sys_pwrite(int fd, const void *buf, size_t count, long offset)
{
    return (int)check0(__syscall_point(SYS_pwrite, fd, (long)buf, (long)count,
                                  offset, 0, 0));
}

int sys_read(int fd, void *buf, size_t count)
{
    return (int)check0(__syscall_point(SYS_read, fd, (long)buf, (long)count, 0, 0, 0));
}

int sys_readv(int fd, const struct iovec *iov, int iovcnt)
{
    return (int)check0(__syscall_point(SYS_readv, fd, (long)iov, iovcnt, 0, 0, 0));
}

int sys_preadv(int fd, const struct iovec *iov, int iovcnt, long offset)
{
    return (int)check0(__syscall_point(SYS_preadv, fd, (long)iov, iovcnt, offset, 0, 0));
}

int sys_writev(int fd, const struct iovec *iov, int iovcnt)
{
    return (int)check0(__syscall_point(SYS_writev, fd, (long)iov, iovcnt, 0, 0, 0));
}

int sys_pwritev(int fd, const struct iovec *iov, int iovcnt, long offset)
{
    return (int)check0(__syscall_point(SYS_pwritev, fd, (long)iov, iovcnt, offset, 0, 0));
}

int sys_open(const char *path, int flags, mode_t mode)
{
    return (int)check0(__syscall_point(SYS_open, (long)path, flags, (long)mode, 0, 0, 0));
}

int sys_openat(int dirfd, const char *path, int flags, mode_t mode)
{
    return (int)check0(__syscall_point(SYS_openat, dirfd, (long)path, flags,
                                  (long)mode, 0, 0));
}

int sys_close(int fd)
{
    return (int)check0(__syscall1(SYS_close, fd));
}

off_t sys_lseek(int fd, off_t offset, int whence)
{
    return (off_t)check0(__syscall3(SYS_lseek, fd, offset, whence));
}

int sys_fstat(int fd, struct kstat *st)
{
    return (int)check0(__syscall2(SYS_fstat, fd, (long)st));
}

int fcntl(int fd, int cmd, ...)
{
    long arg = 0;

    if (cmd != F_GETFL && cmd != F_GETFD) {
        va_list ap;

        va_start(ap, cmd);
        arg = va_arg(ap, long);
        va_end(ap);
    }

    return (int)check0(__syscall3(SYS_fcntl, fd, cmd, arg));
}

int sys_uname(struct utsname *buf)
{
    return (int)check0(__syscall1(SYS_uname, (long)buf));
}

int sys_sysinfo(struct sysinfo *info)
{
    return (int)check0(__syscall1(SYS_sysinfo, (long)info));
}

int sys_getrlimit(int resource, struct rlimit *rlim)
{
    return (int)check0(__syscall2(SYS_getrlimit, resource, (long)rlim));
}

int sys_setrlimit(int resource, const struct rlimit *rlim)
{
    return (int)check0(__syscall2(SYS_setrlimit, resource, (long)rlim));
}

int sys_prlimit(pid_t pid, int resource, const struct rlimit *new, struct rlimit *old)
{
    return (int)check0(__syscall4(SYS_prlimit, pid, resource, (long)new, (long)old));
}

int sys_rt_sigaction(int sig, const struct kernel_sigaction *act, struct kernel_sigaction *oact)
{
    return (int)check0(__syscall4(SYS_rt_sigaction, sig, (long)act, (long)oact, sizeof(sigset_t)));
}

int sys_rt_sigprocmask(int how, const sigset_t *set, sigset_t *oset)
{
    return (int)check0(__syscall4(SYS_rt_sigprocmask, how, (long)set, (long)oset, sizeof(sigset_t)));
}

pid_t sys_getpgid(pid_t pid)
{
    return (pid_t)check0(__syscall1(SYS_getpgid, pid));
}

int sys_setpgid(pid_t pid, pid_t pgid)
{
    return (int)check0(__syscall2(SYS_setpgid, pid, pgid));
}

pid_t sys_setsid(void)
{
    return (pid_t)check0(__syscall0(SYS_setsid));
}

long sys_getdents(int fd, void *buf, unsigned long count)
{
    return check0(__syscall3(SYS_getdents, fd, (long)buf, (long)count));
}

int sys_stat(const char *path, struct kstat *st)
{
    return (int)check0(__syscall2(SYS_stat, (long)path, (long)st));
}

int sys_lstat(const char *path, struct kstat *st)
{
    return (int)check0(__syscall2(SYS_lstat, (long)path, (long)st));
}

int sys_fstatat(int dirfd, const char *path, struct kstat *st, int flags)
{
    return (int)check0(__syscall4(SYS_fstatat, dirfd, (long)path, (long)st,
                                  flags));
}

int sys_access(const char *path, int mode)
{
    return (int)check0(__syscall2(SYS_access, (long)path, mode));
}

int sys_rt_sigqueueinfo(pid_t pid, int sig, const struct siginfo_t *info)
{
    return (int)check0(__syscall3(SYS_rt_sigqueueinfo, pid, sig, (long)info));
}

int sys_mkdir(const char *path, unsigned int mode)
{
    return (int)check0(__syscall2(SYS_mkdir, (long)path, mode));
}

int sys_mknodat(int dirfd, const char *path, unsigned int mode, unsigned int dev)
{
    return (int)check0(__syscall4(SYS_mknodat, dirfd, (long)path, mode, dev));
}

int sys_mkdirat(int dirfd, const char *path, unsigned int mode)
{
    return (int)check0(__syscall3(SYS_mkdirat, dirfd, (long)path, mode));
}

int sys_rmdir(const char *path)
{
    return (int)check0(__syscall1(SYS_rmdir, (long)path));
}

int sys_unlink(const char *path)
{
    return (int)check0(__syscall1(SYS_unlink, (long)path));
}

int sys_unlinkat(int dirfd, const char *path, int flags)
{
    return (int)check0(__syscall3(SYS_unlinkat, dirfd, (long)path, flags));
}

int sys_rename(const char *oldpath, const char *newpath)
{
    return (int)check0(__syscall2(SYS_rename, (long)oldpath, (long)newpath));
}

int sys_renameat(int olddirfd, const char *oldpath, int newdirfd,
                 const char *newpath)
{
    return (int)check0(__syscall4(SYS_renameat, olddirfd, (long)oldpath,
                                  newdirfd, (long)newpath));
}

int sys_fchdir(int fd)
{
    return (int)check0(__syscall1(SYS_fchdir, fd));
}

int sys_chdir(const char *path)
{
    return (int)check0(__syscall1(SYS_chdir, (long)path));
}

long sys_getcwd(char *buf, unsigned long size)
{
    return check0(__syscall2(SYS_getcwd, (long)buf, (long)size));
}

int sys_link(const char *oldpath, const char *newpath)
{
    return (int)check0(__syscall2(SYS_link, (long)oldpath, (long)newpath));
}

int sys_symlink(const char *target, const char *linkpath)
{
    return (int)check0(__syscall2(SYS_symlink, (long)target, (long)linkpath));
}

int sys_readlink(const char *path, char *buf, unsigned long bufsiz)
{
    return (int)check0(__syscall3(SYS_readlink, (long)path, (long)buf, (long)bufsiz));
}

int sys_chmod(const char *path, unsigned int mode)
{
    return (int)check0(__syscall2(SYS_chmod, (long)path, mode));
}

int sys_fchmod(int fd, unsigned int mode)
{
    return (int)check0(__syscall2(SYS_fchmod, fd, mode));
}

int sys_chown(const char *path, int uid, int gid)
{
    return (int)check0(__syscall3(SYS_chown, (long)path, uid, gid));
}

int sys_fchown(int fd, int uid, int gid)
{
    return (int)check0(__syscall3(SYS_fchown, fd, uid, gid));
}

int sys_utimensat(int dirfd, const char *path, const struct timespec *times,
                  int flags)
{
    return (int)check0(__syscall4(SYS_utimensat, dirfd, (long)path, (long)times,
                                  flags));
}

int sys_fallocate(int fd, int mode, long offset, long length)
{
    return (int)check0(__syscall4(SYS_fallocate, fd, mode, offset, length));
}

ssize_t sys_copy_file_range(int in, long *in_offset, int out, long *out_offset,
                            size_t count, unsigned int flags)
{
    return check0(__syscall6(SYS_copy_file_range, in, (long)in_offset, out,
                             (long)out_offset, (long)count, flags));
}

ssize_t sys_sendfile(int out, int in, long *offset, size_t count)
{
    return check0(__syscall4(SYS_sendfile, out, in, (long)offset, (long)count));
}

int sys_mount(const char *source, const char *target, const char *type,
              unsigned long flags, const void *data)
{
    return (int)check0(__syscall5(SYS_mount, (long)source, (long)target, (long)type,
                                  (long)flags, (long)data));
}

int sys_umount2(const char *target, int flags)
{
    return (int)check0(__syscall2(SYS_umount2, (long)target, flags));
}

int sys_statfs(const char *path, struct statfs *buf)
{
    return (int)check0(__syscall2(SYS_statfs, (long)path, (long)buf));
}

int sys_fstatfs(int fd, struct statfs *buf)
{
    return (int)check0(__syscall2(SYS_fstatfs, fd, (long)buf));
}

int sys_truncate(const char *path, long length)
{
    return (int)check0(__syscall2(SYS_truncate, (long)path, length));
}

int sys_ftruncate(int fd, long length)
{
    return (int)check0(__syscall2(SYS_ftruncate, fd, length));
}

int sys_fsync(int fd)
{
    return (int)check0(__syscall_point(SYS_fsync, fd, 0, 0, 0, 0, 0));
}

int sys_fdatasync(int fd)
{
    return (int)check0(__syscall_point(SYS_fdatasync, fd, 0, 0, 0, 0, 0));
}

void sys_sync(void)
{
    __syscall0(SYS_sync);
}

int sys_poll(struct pollfd *fds, unsigned long nfds, int timeout)
{
    return (int)check0(__syscall_point(SYS_poll, (long)fds, (long)nfds, timeout, 0, 0, 0));
}

int sys_select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
               struct timeval *timeout)
{
    return (int)check0(__syscall_point(SYS_select, nfds, (long)readfds,
                                  (long)writefds, (long)exceptfds,
                                  (long)timeout, 0));
}

int sys_ppoll(struct pollfd *fds, unsigned long nfds,
              const struct timespec *timeout, const sigset_t *sigmask,
              size_t sigsetsize)
{
    return (int)check0(__syscall_point(SYS_ppoll, (long)fds, (long)nfds,
                                  (long)timeout, (long)sigmask,
                                  (long)sigsetsize, 0));
}

int sys_epoll_create1(int flags)
{
    return (int)check0(__syscall1(SYS_epoll_create1, flags));
}

int sys_epoll_ctl(int epfd, int op, int fd, struct epoll_event *event)
{
    return (int)check0(__syscall4(SYS_epoll_ctl, epfd, op, fd, (long)event));
}

int sys_epoll_wait(int epfd, struct epoll_event *events, int maxevents,
                   int timeout)
{
    return (int)check0(__syscall_point(SYS_epoll_wait, epfd, (long)events,
                                  maxevents, timeout, 0, 0));
}

int sys_epoll_pwait(int epfd, struct epoll_event *events, int maxevents,
                    int timeout, const sigset_t *sigmask, size_t sigsetsize)
{
    return (int)check0(__syscall_point(SYS_epoll_pwait, epfd, (long)events,
                                  maxevents, timeout, (long)sigmask,
                                  (long)sigsetsize));
}

int sys_pselect(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
                const struct timespec *timeout, const sigset_t *sigmask)
{
    return (int)check0(__syscall_point(SYS_pselect, nfds, (long)readfds,
                                  (long)writefds, (long)exceptfds,
                                  (long)timeout, (long)sigmask));
}

int sys_prctl(int option, unsigned long arg2, unsigned long arg3, unsigned long arg4,
              unsigned long arg5)
{
    return (int)check0(__syscall5(SYS_prctl, option, (long)arg2, (long)arg3, (long)arg4,
                                  (long)arg5));
}

int sys_init_module(const void *image, size_t size, const char *params)
{
    return (int)check0(__syscall3(SYS_init_module, (long)image, (long)size, (long)params));
}

int sys_finit_module(int fd, const char *params, int flags)
{
    return (int)check0(__syscall3(SYS_finit_module, fd, (long)params, flags));
}

int sys_delete_module(const char *name, unsigned int flags)
{
    return (int)check0(__syscall2(SYS_delete_module, (long)name, (long)flags));
}

int sys_eventfd2(unsigned int initval, int flags)
{
    return (int)check0(__syscall2(SYS_eventfd2, initval, flags));
}

int sys_rt_sigsuspend(const sigset_t *mask)
{
    return (int)check0(__syscall_point(SYS_rt_sigsuspend, (long)mask,
                                  sizeof(*mask), 0, 0, 0, 0));
}

int sys_rt_sigtimedwait(const sigset_t *set, struct siginfo_t *info,
                        const struct timespec *timeout)
{
    return (int)check0(__syscall_point(SYS_rt_sigtimedwait, (long)set, (long)info,
                                  (long)timeout, sizeof(*set), 0, 0));
}

int sys_timerfd_create(clockid_t clock, int flags)
{
    return (int)check0(__syscall2(SYS_timerfd_create, clock, flags));
}

int sys_timerfd_settime(int fd, int flags, const struct itimerspec *value,
                        struct itimerspec *old)
{
    return (int)check0(__syscall4(SYS_timerfd_settime, fd, flags, (long)value,
                                  (long)old));
}

int sys_timerfd_gettime(int fd, struct itimerspec *value)
{
    return (int)check0(__syscall2(SYS_timerfd_gettime, fd, (long)value));
}

int sys_signalfd4(int fd, const sigset_t *mask, int flags)
{
    return (int)check0(__syscall4(SYS_signalfd4, fd, (long)mask, sizeof(*mask),
                                  flags));
}

int sys_setitimer(int which, const struct itimerval *value,
                  struct itimerval *old)
{
    return (int)check0(__syscall3(SYS_setitimer, which, (long)value, (long)old));
}

int sys_getrusage(int who, struct rusage *usage)
{
    return (int)check0(__syscall2(SYS_getrusage, who, (long)usage));
}

int sys_getitimer(int which, struct itimerval *value)
{
    return (int)check0(__syscall2(SYS_getitimer, which, (long)value));
}

/* Returns 0 or a negative error number: clock_nanosleep() does not use errno. */
int sys_clock_nanosleep(clockid_t clock, int flags, const struct timespec *req,
                        struct timespec *rem)
{
    return (int)__syscall_point(SYS_clock_nanosleep, clock, flags, (long)req,
                                (long)rem, 0, 0);
}

int sys_timer_create(clockid_t clock, struct sigevent *event, int *id)
{
    return (int)check0(__syscall3(SYS_timer_create, clock, (long)event,
                                  (long)id));
}

int sys_timer_settime(int id, int flags, const struct itimerspec *value,
                      struct itimerspec *old)
{
    return (int)check0(__syscall4(SYS_timer_settime, id, flags, (long)value,
                                  (long)old));
}

int sys_timer_gettime(int id, struct itimerspec *value)
{
    return (int)check0(__syscall2(SYS_timer_gettime, id, (long)value));
}

int sys_timer_getoverrun(int id)
{
    return (int)check0(__syscall1(SYS_timer_getoverrun, id));
}

int sys_timer_delete(int id)
{
    return (int)check0(__syscall1(SYS_timer_delete, id));
}

int sys_kill(pid_t pid, int sig)
{
    return (int)check0(__syscall2(SYS_kill, pid, sig));
}

int sys_tkill(pid_t tid, int sig)
{
    return (int)check0(__syscall2(SYS_tkill, tid, sig));
}

int sys_sigaltstack(const stack_t *ss, stack_t *oss)
{
    return (int)check0(__syscall2(SYS_sigaltstack, (long)ss, (long)oss));
}

int sys_rt_sigpending(sigset_t *set)
{
    return (int)check0(__syscall2(SYS_rt_sigpending, (long)set, sizeof(sigset_t)));
}

int sys_ioctl(int fd, unsigned long request, ...)
{
    void *argp;
    va_list ap;

    /* The kernel only implements TIOCGWINSZ, which takes a pointer to a
     * struct winsize. Pass that pointer through verbatim; callers are
     * responsible for pointing it at a valid struct. */
    va_start(ap, request);
    argp = va_arg(ap, void *);
    va_end(ap);
    return (int)check0(__syscall3(SYS_ioctl, fd, (long)request,
                       (long)argp));
}

long sys_brk(void *addr)
{
    /* brk(0) returns the current break; brk(addr) returns the new break or
     * the old one on failure. The return is not errno-encoded. */
    return __syscall1(SYS_brk, (long)addr);
}

void *sys_mmap(void *addr, size_t length, int prot, int flags, int fd,
           off_t offset)
{
    long ret = __syscall6(SYS_mmap, (long)addr, (long)length, prot, flags, fd,
                  offset);
    if (ret < 0) {
        __errno = (int)(-ret);
        return MAP_FAILED;
    }
    return (void *)ret;
}

int sys_munmap(void *addr, size_t length)
{
    return (int)check0(__syscall2(SYS_munmap, (long)addr, (long)length));
}

int sys_mprotect(void *addr, size_t len, int prot)
{
    return (int)check0(__syscall3(SYS_mprotect, (long)addr, (long)len, prot));
}

void *sys_mremap(void *addr, size_t old_len, size_t new_len, int flags, void *to)
{
    long ret = __syscall5(SYS_mremap, (long)addr, (long)old_len, (long)new_len, flags,
                          (long)to);

    if (ret < 0) {
        __errno = (int)-ret;
        return MAP_FAILED;
    }
    return (void *)ret;
}

int sys_madvise(void *addr, size_t len, int advice)
{
    return (int)check0(__syscall3(SYS_madvise, (long)addr, (long)len, advice));
}

int sys_mlock(const void *addr, size_t len)
{
    return (int)check0(__syscall2(SYS_mlock, (long)addr, (long)len));
}

int sys_msync(void *addr, size_t len, int flags)
{
    return (int)check0(__syscall3(SYS_msync, (long)addr, (long)len, flags));
}

int sys_munlock(const void *addr, size_t len)
{
    return (int)check0(__syscall2(SYS_munlock, (long)addr, (long)len));
}

pid_t sys_getpid(void)
{
    return (pid_t)__syscall0(SYS_getpid);
}

pid_t sys_gettid(void)
{
    return (pid_t)__syscall0(SYS_gettid);
}

pid_t sys_getppid(void)
{
    return (pid_t)__syscall0(SYS_getppid);
}

int sys_sched_yield(void)
{
    return (int)check0(__syscall0(SYS_sched_yield));
}

int sys_getcpu(unsigned *cpu, void *cache)
{
    return (int)check0(__syscall2(SYS_getcpu, (long)cpu, (long)cache));
}

long syscall(long number, ...)
{
    long a[6];
    va_list args;

    /* Those that the call does not have are not looked at. */
    va_start(args, number);
    for (int i = 0; i < 6; i++)
        a[i] = va_arg(args, long);
    va_end(args);
    return check0(__syscall6(number, a[0], a[1], a[2], a[3], a[4], a[5]));
}

int sys_clock_settime(clockid_t clock, const struct timespec *ts)
{
    return (int)check0(__syscall2(SYS_clock_settime, clock, (long)ts));
}

int sys_clock_adjtime(clockid_t clock, struct timex *tx)
{
    return (int)check0(__syscall2(SYS_clock_adjtime, clock, (long)tx));
}

int sys_clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    return (int)check0(__syscall2(SYS_clock_gettime, clk_id, (long)tp));
}

int sys_nanosleep(const struct timespec *req, struct timespec *rem)
{
    return (int)check0(__syscall_point(SYS_nanosleep, (long)req, (long)rem, 0, 0, 0, 0));
}

int sys_pipe(int pipefd[2])
{
    return (int)check0(__syscall1(SYS_pipe, (long)pipefd));
}

int sys_pipe2(int pipefd[2], int flags)
{
    return (int)check0(__syscall2(SYS_pipe2, (long)pipefd, flags));
}

/*
 * Both of these are noreturn, and it has to be visible to callers rather than
 * only true: exit(), _Exit() and abort() are declared _Noreturn, and a
 * _Noreturn function that reaches its closing brace is undefined behaviour --
 * the compiler is entitled to assume the end of the function is unreachable
 * and to delete whatever it thinks only runs after the process is gone.
 *
 * SYS_exit terminates one task and SYS_exit_group terminates the process. Both
 * are wired in the kernel's dispatch table. If either ever returns, the right
 * answer is to stop here rather than fall back into the caller: continuing past
 * exit() would run atexit handlers and stdio flushing twice, or, for _exit(),
 * re-enter the caller's shutdown path.
 */
void sys_exit(int status) __attribute__((noreturn));
void sys_exit_group(int status) __attribute__((noreturn));

void sys_exit(int status)
{
    __syscall1(SYS_exit, status);
    for (;;)
        __asm__ __volatile__("hlt");
}

void sys_exit_group(int status)
{
    __syscall1(SYS_exit_group, status);
    for (;;)
        __asm__ __volatile__("hlt");
}

int sys_dup(int oldfd)
{
    return (int)check0(__syscall1(SYS_dup, oldfd));
}

int sys_dup3(int oldfd, int newfd, int flags)
{
    return (int)check0(__syscall3(SYS_dup3, oldfd, newfd, flags));
}

int sys_dup2(int oldfd, int newfd)
{
    /* dup2 must return newfd exactly, which dup() cannot do. When the two
     * numbers are equal POSIX only asks that oldfd be valid. */
    if (oldfd == newfd) {
        if (check0(__syscall3(SYS_fcntl, oldfd, F_GETFD, 0)) < 0)
            return -1;
        return newfd;
    }
    return (int)check0(__syscall3(SYS_dup3, oldfd, newfd, 0));
}

int sys_execve(const char *path, char *const argv[], char *const envp[])
{
    /*
     * Reached only when execve *failed*, which is the only way an exec can
     * return. It used to end in __builtin_unreachable(), which told the
     * compiler the branch was impossible -- so execve() of a path that does
     * not exist, a case the kernel reaches every time (it only accepts
     * /init, /bin/init and /sbin/init), was undefined behaviour with the
     * errno it had just set as the only evidence.
     */
    return (int)check0(__syscall3(SYS_execve, (long)path, (long)argv,
                     (long)envp));
}

pid_t sys_fork(void)
{
    return (pid_t)check0(__syscall0(SYS_fork));
}

int sys_waitid(int idtype, unsigned int id, struct siginfo_t *infop, int options)
{
    return (int)check0(__syscall_point(SYS_waitid, idtype, (long)id, (long)infop,
                                  options, 0, 0));
}

pid_t sys_wait4(pid_t pid, int *wstatus, int options, struct rusage *rusage)
{
    return (pid_t)check0(__syscall_point(SYS_wait4, pid, (long)wstatus, options,
                    (long)rusage, 0, 0));
}

uid_t sys_getuid(void)
{
    return (uid_t)__syscall0(SYS_getuid);
}

gid_t sys_getgid(void)
{
    return (gid_t)__syscall0(SYS_getgid);
}

int sys_getresuid(uid_t *real, uid_t *effective, uid_t *saved)
{
    return (int)check0(__syscall3(SYS_getresuid, (long)real, (long)effective, (long)saved));
}

int sys_getresgid(gid_t *real, gid_t *effective, gid_t *saved)
{
    return (int)check0(__syscall3(SYS_getresgid, (long)real, (long)effective, (long)saved));
}

int sys_setuid(uid_t uid)
{
    return (int)check0(__syscall1(SYS_setuid, uid));
}

int sys_setgid(gid_t gid)
{
    return (int)check0(__syscall1(SYS_setgid, gid));
}

int sys_setresuid(uid_t real, uid_t effective, uid_t saved)
{
    return (int)check0(__syscall3(SYS_setresuid, real, effective, saved));
}

int sys_setfsuid(uid_t uid)
{
    return (int)check0(__syscall1(SYS_setfsuid, uid));
}

int sys_setfsgid(gid_t gid)
{
    return (int)check0(__syscall1(SYS_setfsgid, gid));
}

int sys_setresgid(gid_t real, gid_t effective, gid_t saved)
{
    return (int)check0(__syscall3(SYS_setresgid, real, effective, saved));
}

int sys_getgroups(int size, gid_t *list)
{
    return (int)check0(__syscall2(SYS_getgroups, size, (long)list));
}

int sys_setgroups(size_t count, const gid_t *list)
{
    return (int)check0(__syscall2(SYS_setgroups, (long)count, (long)list));
}

pid_t sys_getsid(pid_t pid)
{
    return (pid_t)check0(__syscall1(SYS_getsid, pid));
}

ssize_t sys_getrandom(void *buf, size_t size, unsigned flags)
{
    return (ssize_t)check0(__syscall3(SYS_getrandom, (long)buf, (long)size, flags));
}

mode_t sys_umask(mode_t mask)
{
    return (mode_t)__syscall1(SYS_umask, mask);
}

int sys_faccessat(int dirfd, const char *path, int mode, int flags)
{
    return (int)check0(__syscall4(SYS_faccessat, dirfd, (long)path, mode, flags));
}

int sys_fchmodat(int dirfd, const char *path, mode_t mode, int flags)
{
    return (int)check0(__syscall4(SYS_fchmodat, dirfd, (long)path, mode, flags));
}

int sys_fchownat(int dirfd, const char *path, uid_t uid, gid_t gid, int flags)
{
    return (int)check0(__syscall5(SYS_fchownat, dirfd, (long)path, uid, gid, flags));
}

/*
 * arch_prctl, raw. Two reasons this is not shaped like the wrappers above.
 *
 * It returns the kernel's value verbatim instead of -1 with __errno set,
 * because its only caller so far is the startup path that installs the thread
 * pointer, and that path cannot be trusted to store into __errno: __errno is
 * itself thread-local, so a failing arch_prctl reporting its failure by
 * writing to the thing that is broken is a trap. See __libc_setup_tls in
 * crt1.c.
 *
 * And it is not prctl: the codes are a separate namespace (ARCH_SET_FS and
 * friends, Linux's values) under a separate number, because this call is about
 * the calling thread's register state and nothing else.
 */
long sys_arch_prctl(unsigned long code, unsigned long addr)
{
    return __syscall2(SYS_arch_prctl, (long)code, (long)addr);
}

ssize_t sys_get_init_cmd(char *buf, size_t len)
{
    return (ssize_t)check0(__syscall2(SYS_get_init_cmd, (long)buf, (long)len));
}

int sys_shutdown(int fn)
{
    return (int)check0(__syscall1(SYS_shutdown, fn));
}

/* --------------------------------------------------------------- audio ----- */

ssize_t sys_audio_write(const void *buf, size_t count)
{
    return (ssize_t)check0(__syscall2(SYS_audio_write, (long)buf, (long)count));
}

int sys_audio_stop(void)
{
    return (int)check0(__syscall0(SYS_audio_stop));
}

int sys_audio_set_format(unsigned int rate)
{
    return (int)check0(__syscall1(SYS_audio_set_format, (long)rate));
}
