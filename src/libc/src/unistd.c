/*
 * unistd.c — POSIX unistd wrappers over the kernel ABI.
 *
 * write, read, close, open, lseek, fsync, isatty, unlink, sleep, usleep,
 * nanosleep, alarm, pause, getpid, gettid, getppid, sysconf, getpagesize,
 * getauxval, _exit, execve, fork, waitpid, wait4, pipe, chdir, getuid,
 * geteuid, getgid, getegid, fchdir, truncate, getcwd, dup, dup2.
 *
 * getauxval searches the saved auxv (__libc_auxv set by crt1) for the type.
 * The kernel publishes AT_PHDR, AT_PHNUM, AT_PAGESZ, AT_BASE, AT_ENTRY,
 * AT_UID, AT_EUID, AT_GID, AT_RANDOM and AT_ABI_VERSION, terminated by
 * AT_NULL (process.c build_user_stack). There is no AT_EGID.
 * sysconf handles _SC_PAGESIZE, _SC_NPROCESSORS_ONLN, _SC_PID_MAX,
 * _SC_USER_PROCESSES; others return -1/ENOSYS.
 * fork calls sys_fork (declared extern, kernel-side concurrent) and resets
 * allocator state in the child.
 * execve calls sys_execve (declared extern, defined in syscall.c).
 * sleep/usleep via sys_nanosleep; a signal ends them early, as in POSIX.
 */
#include <sys/sendfile.h>
#include <unistd.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <termios.h>
#include <time.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Missing POSIX types not in sys/types.h */
typedef uint32_t uid_t;
typedef uint32_t gid_t;


/* Internal syscall wrappers (from syscall.c) */
extern int sys_write(int fd, const void *buf, size_t count);
extern int sys_read(int fd, void *buf, size_t count);
extern int sys_readv(int fd, const struct iovec *iov, int iovcnt);
extern int sys_writev(int fd, const struct iovec *iov, int iovcnt);
extern int sys_preadv(int fd, const struct iovec *iov, int iovcnt, long offset);
extern int sys_pwritev(int fd, const struct iovec *iov, int iovcnt, long offset);
extern int sys_pread(int fd, void *buf, size_t count, long offset);
extern int sys_pwrite(int fd, const void *buf, size_t count, long offset);
extern int sys_close(int fd);
extern int sys_open(const char *path, int flags, mode_t mode);
extern int sys_openat(int dirfd, const char *path, int flags, mode_t mode);
extern off_t sys_lseek(int fd, off_t offset, int whence);
extern pid_t sys_getpid(void);
extern pid_t sys_gettid(void);
extern pid_t sys_getppid(void);
extern int sys_sched_yield(void);
extern int sys_clock_gettime(clockid_t clk_id, struct timespec *tp);
extern int sys_nanosleep(const struct timespec *req, struct timespec *rem);
extern int sys_pipe(int pipefd[2]);
extern int sys_pipe2(int pipefd[2], int flags);
extern void sys_exit_group(int status);
extern int sys_ftruncate(int fd, long length);
extern int sys_fsync(int fd);
extern int sys_fdatasync(int fd);
extern void sys_sync(void);
extern int sys_dup(int oldfd);
extern int sys_dup2(int oldfd, int newfd);
extern int sys_dup3(int oldfd, int newfd, int flags);
extern pid_t sys_getpgid(pid_t pid);
extern int sys_setpgid(pid_t pid, pid_t pgid);
extern pid_t sys_setsid(void);
extern int sys_execve(const char *path, char *const argv[], char *const envp[]);
extern pid_t sys_fork(void);
extern pid_t sys_wait4(pid_t pid, int *wstatus, int options, void *rusage);
extern int sys_waitid(int idtype, unsigned int id, struct siginfo_t *infop,
                      int options);
extern uid_t sys_getuid(void);
extern uid_t sys_geteuid(void);
extern gid_t sys_getgid(void);
extern gid_t sys_getegid(void);
extern int sys_getcpu(unsigned *cpu, void *cache);
extern int sys_ioctl(int fd, unsigned long request, ...);

/* sys_mmap / sys_munmap / sys_mprotect live in syscall.c, which owns the ABI
 * wrappers; they are redeclared here because sys/mman.h exposes only the public
 * mmap/munmap/mprotect spellings. */
extern void *sys_mmap(void *addr, size_t length, int prot, int flags, int fd,
              off_t offset);
extern int sys_munmap(void *addr, size_t length);
extern int sys_mprotect(void *addr, size_t len, int prot);
extern void *sys_mremap(void *addr, size_t old_len, size_t new_len, int flags, void *to);
extern int sys_madvise(void *addr, size_t len, int advice);
extern int sys_mlock(const void *addr, size_t len);
extern int sys_munlock(const void *addr, size_t len);
extern int sys_msync(void *addr, size_t len, int flags);

extern void sys_exit_group(int status) __attribute__((noreturn));

/* crt1.c owns the process vector. The type here has to match its definition
 * exactly: declaring it as `void *` compiled and linked, and was still a
 * constraint violation (C11 6.2.7) that happened to be harmless because both
 * are pointers. */
extern unsigned long *__libc_auxv;
extern void __libc_init(void);

/* Reset allocator state after fork */
extern void __malloc_fork_child(void);


/* -------------------------- basic I/O wrappers ----------------------------- */

int write(int fd, const void *buf, size_t count)
{
    return sys_write(fd, buf, count);
}

int read(int fd, void *buf, size_t count)
{
    return sys_read(fd, buf, count);
}

ssize_t readv(int fd, const struct iovec *iov, int iovcnt)
{
    return (ssize_t)sys_readv(fd, iov, iovcnt);
}

ssize_t pwritev(int fd, const struct iovec *iov, int iovcnt, off_t offset)
{
    return (ssize_t)sys_pwritev(fd, iov, iovcnt, (long)offset);
}

ssize_t preadv(int fd, const struct iovec *iov, int iovcnt, off_t offset)
{
    return (ssize_t)sys_preadv(fd, iov, iovcnt, (long)offset);
}

ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
{
    return (ssize_t)sys_writev(fd, iov, iovcnt);
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    return (ssize_t)sys_pread(fd, buf, count, (long)offset);
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    return (ssize_t)sys_pwrite(fd, buf, count, (long)offset);
}

int close(int fd)
{
    return sys_close(fd);
}

int open(const char *pathname, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return sys_open(pathname, flags, mode);
}

int openat(int dirfd, const char *pathname, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return sys_openat(dirfd, pathname, flags, mode);
}

off_t lseek(int fd, off_t offset, int whence)
{
    return sys_lseek(fd, offset, whence);
}

int fsync(int fd)
{
    return sys_fsync(fd);
}

int fdatasync(int fd)
{
    return sys_fdatasync(fd);
}

void sync(void)
{
    sys_sync();
}

int ftruncate(int fd, off_t length)
{
    return sys_ftruncate(fd, length);
}


int isatty(int fd)
{
    struct termios t;

    return tcgetattr(fd, &t) == 0;
}

int dup(int oldfd)
{
    return sys_dup(oldfd);
}

int dup2(int oldfd, int newfd)
{
    return sys_dup2(oldfd, newfd);
}

int dup3(int oldfd, int newfd, int flags)
{
    return sys_dup3(oldfd, newfd, flags);
}

int pipe(int pipefd[2])
{
    return sys_pipe(pipefd);
}

int pipe2(int pipefd[2], int flags)
{
    return sys_pipe2(pipefd, flags);
}

/* --------------------------- process management ---------------------------- */

pid_t getpid(void)
{
    return sys_getpid();
}

pid_t gettid(void)
{
    return sys_gettid();
}

pid_t getpgid(pid_t pid)
{
    return sys_getpgid(pid);
}

pid_t getpgrp(void)
{
    return sys_getpgid(0);
}

int setpgid(pid_t pid, pid_t pgid)
{
    return sys_setpgid(pid, pgid);
}

pid_t setsid(void)
{
    return sys_setsid();
}

pid_t getppid(void)
{
    return sys_getppid();
}

pid_t fork(void)
{
    pid_t ret = sys_fork();

    if (ret == 0) {
        /* Child process: reset allocator state and reinitialize.
         * __malloc_fork_child() drops the parent's cached chunks so
         * the child does not hand out blocks the parent still owns.
         * A fresh arena is created by the first malloc(1) below.
         *
         * __libc_init() is NOT called here: it re-runs the full libc
         * startup (stack guard, atexit, etc.) which only needs to
         * happen once, at process creation. The allocator reset is
         * all the child needs. */
        __malloc_fork_child();
        {
            void *p = malloc(1);

            if (p)
                free(p);
        }
    }
    return ret;
}

int execve(const char *path, char *const argv[], char *const envp[])
{
    return sys_execve(path, argv, envp);
}

int execv(const char *path, char *const argv[])
{
    return execve(path, argv, environ);
}

/*
 * execvp searches PATH, as a shell does. A name containing a slash is a path
 * and is tried as given. When PATH is unset or empty the usual default
 * applies. If every candidate fails with ENOENT or ENOTDIR the last error is
 * reported.
 */
int execvpe(const char *file, char *const argv[], char *const envp[])
{
    const char *path;
    char dirbuf[512];
    char candidate[768];

    if (!file || !*file)
        return execve(file, argv, envp);
    if (strchr(file, '/'))
        return execve(file, argv, envp);

    path = getenv("PATH");
    if (!path || !*path)
        path = "/bin:/usr/bin";

    while (*path) {
        const char *colon = strchr(path, ':');
        size_t len = colon ? (size_t)(colon - path) : strlen(path);

        if (len >= sizeof(dirbuf))
            len = sizeof(dirbuf) - 1;
        memcpy(dirbuf, path, len);
        dirbuf[len] = '\0';

        if (len == 0)
            snprintf(candidate, sizeof(candidate), "%s", file);
        else
            snprintf(candidate, sizeof(candidate), "%s/%s", dirbuf, file);

        execve(candidate, argv, envp);
        if (errno != ENOENT && errno != ENOTDIR)
            return -1;

        if (!colon)
            break;
        path = colon + 1;
    }
    execve(file, argv, envp);
    return -1;
}

int execvp(const char *file, char *const argv[])
{
    return execvpe(file, argv, environ);
}

pid_t wait(int *wstatus)
{
    return waitpid(-1, wstatus, 0);
}

pid_t waitpid(pid_t pid, int *wstatus, int options)
{
    return wait4(pid, wstatus, options, NULL);
}

pid_t wait4(pid_t pid, int *wstatus, int options, void *rusage)
{
    return sys_wait4(pid, wstatus, options, rusage);
}

int waitid(idtype_t idtype, id_t id, struct siginfo_t *infop, int options)
{
    return sys_waitid(idtype, id, infop, options);
}

/* Ends the whole process, as POSIX says. A thread ends with pthread_exit(). */
void _exit(int status)
{
    sys_exit_group(status);
}


/* ------------------------------- time/sleep -------------------------------- */

/*
 * sleep returns the number of seconds left unslept, which is 0 when the sleep
 * completed. The kernel only writes *rem on -EINTR, so the "did it finish?"
 * question cannot be answered by reading rem afterwards -- that read an
 * uninitialised stack frame. It is answered by whether nanosleep returned 0.
 */
/* Returns the seconds that were left when a signal ended the sleep, rounded up so
 * that an interrupted sleep does not look like a complete one. */
unsigned int sleep(unsigned int seconds)
{
    struct timespec req = { .tv_sec = seconds, .tv_nsec = 0 };
    struct timespec rem = { .tv_sec = 0, .tv_nsec = 0 };

    if (nanosleep(&req, &rem) == 0)
        return 0;
    return (unsigned int)rem.tv_sec + (rem.tv_nsec != 0);
}

int usleep(useconds_t usec)
{
    struct timespec req = { .tv_sec = usec / 1000000, .tv_nsec = (usec % 1000000) * 1000 };

    return nanosleep(&req, NULL);
}

int pause(void)
{
    sigset_t mask;

    if (sigprocmask(SIG_SETMASK, NULL, &mask) < 0)
        return -1;
    return sigsuspend(&mask);
}

/* -------------------------------- sysconf ---------------------------------- */

/*
 * _SC_PAGESIZE and the cpu count are answers, not queries: there is no
 * scheduler interface on this target to ask, so _SC_NPROCESSORS_ONLN reports
 * what the kernel was built for rather than what the machine has. Naming the
 * selectors instead of repeating their numbers matters because the header's
 * values are the POSIX ones, not an internal enumeration, and a program that
 * passes _SC_NPROCESSORS_CONF must not silently get _SC_NPROCESSORS_ONLN.
 */
long sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE:
        return (long)getpagesize();
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF:
        return 8;
    case _SC_PID_MAX:
        return 32768;
    case _SC_USER_PROCESSES:
        return 64;
    default:
        __errno = ENOSYS;
        return -1;
    }
}

int getpagesize(void)
{
    /* AT_PAGESZ when the kernel published it, the build's page size
     * otherwise. It always publishes it, but a program that runs before
     * the auxv is walked should still get the right answer. */
    long aux_pagesz = getauxval(AT_PAGESZ);

    return aux_pagesz > 0 ? (int)aux_pagesz : 4096;
}

/* ----------------------------- cpu identity -------------------------------- */

int getcpu(unsigned *cpu, unsigned *node)
{
    unsigned pair = 0;
    int ret;

    ret = sys_getcpu(&pair, NULL);
    if (ret < 0)
        return -1;
    if (cpu)
        *cpu = pair;
    if (node)
        *node = 0;   /* one NUMA node is the whole topology here */
    return 0;
}

/* --------------------------- memory mapping -------------------------------- */

void *mmap(void *addr, size_t length, int prot, int flags, int fd,
       off_t offset)
{
    return sys_mmap(addr, length, prot, flags, fd, offset);
}

int munmap(void *addr, size_t length)
{
    return sys_munmap(addr, length);
}

int mprotect(void *addr, size_t len, int prot)
{
    return sys_mprotect(addr, len, prot);
}

void *mremap(void *addr, size_t old_len, size_t new_len, int flags, ...)
{
    void *to = NULL;

    if (flags & MREMAP_FIXED) {
        va_list ap;

        va_start(ap, flags);
        to = va_arg(ap, void *);
        va_end(ap);
    }
    return sys_mremap(addr, old_len, new_len, flags, to);
}

int madvise(void *addr, size_t len, int advice)
{
    return sys_madvise(addr, len, advice);
}

int mlock(const void *addr, size_t len)
{
    return sys_mlock(addr, len);
}

int msync(void *addr, size_t len, int flags)
{
    return sys_msync(addr, len, flags);
}

int munlock(const void *addr, size_t len)
{
    return sys_munlock(addr, len);
}

int ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *argp;
    int ret;

    va_start(ap, request);
    argp = va_arg(ap, void *);
    va_end(ap);
    ret = sys_ioctl(fd, request, argp);
    return ret;
}

/* -------------------------------- getauxval -------------------------------- */

long getauxval(long type)
{
    if (!__libc_auxv)
        return 0;
    unsigned long *auxv = (unsigned long *)__libc_auxv;
    while (auxv[0] != AT_NULL) {
        if (auxv[0] == (unsigned long)type)
            return (long)auxv[1];
        auxv += 2;
    }
    return 0;
}

/* ------------------------------ user/group --------------------------------- */

uid_t getuid(void)
{
    return (uid_t)sys_getuid();
}

uid_t geteuid(void)
{
    return (uid_t)sys_geteuid();
}

gid_t getgid(void)
{
    return (gid_t)sys_getgid();
}

gid_t getegid(void)
{
    return (gid_t)sys_getegid();
}

/* ---------------------------- filesystem stubs ----------------------------- */

extern int sys_chdir(const char *path);
extern int sys_fchdir(int fd);
extern long sys_getcwd(char *buf, unsigned long size);
extern int sys_unlink(const char *path);
extern int sys_unlinkat(int dirfd, const char *path, int flags);
extern int sys_rmdir(const char *path);
extern int sys_rename(const char *oldpath, const char *newpath);
extern int sys_renameat(int olddirfd, const char *oldpath, int newdirfd,
                        const char *newpath);
extern int sys_link(const char *oldpath, const char *newpath);
extern int sys_symlink(const char *target, const char *linkpath);
extern int sys_readlink(const char *path, char *buf, unsigned long bufsiz);
extern int sys_access(const char *path, int mode);
extern int sys_truncate(const char *path, long length);
extern int sys_fallocate(int fd, int mode, long offset, long length);
extern ssize_t sys_copy_file_range(int in, long *in_offset, int out,
                                   long *out_offset, size_t count,
                                   unsigned int flags);
extern ssize_t sys_sendfile(int out, int in, long *offset, size_t count);
extern int sys_ftruncate(int fd, long length);

int chdir(const char *path)
{
    return sys_chdir(path);
}

int fchdir(int fd)
{
    return sys_fchdir(fd);
}

char *getcwd(char *buf, size_t size)
{
    if (sys_getcwd(buf, size) < 0)
        return NULL;
    return buf;
}

int unlink(const char *pathname)
{
    return sys_unlink(pathname);
}

int unlinkat(int dirfd, const char *pathname, int flags)
{
    return sys_unlinkat(dirfd, pathname, flags);
}

int rmdir(const char *pathname)
{
    return sys_rmdir(pathname);
}

int rename(const char *oldpath, const char *newpath)
{
    return sys_rename(oldpath, newpath);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd,
             const char *newpath)
{
    return sys_renameat(olddirfd, oldpath, newdirfd, newpath);
}

int link(const char *oldpath, const char *newpath)
{
    return sys_link(oldpath, newpath);
}

int symlink(const char *target, const char *linkpath)
{
    return sys_symlink(target, linkpath);
}

ssize_t readlink(const char *path, char *buf, size_t bufsiz)
{
    return sys_readlink(path, buf, bufsiz);
}

int access(const char *pathname, int mode)
{
    return sys_access(pathname, mode);
}

int truncate(const char *path, off_t length)
{
    return sys_truncate(path, length);
}

int fallocate(int fd, int mode, off_t offset, off_t length)
{
    return sys_fallocate(fd, mode, offset, length);
}

int posix_fallocate(int fd, off_t offset, off_t length)
{
    int saved = errno;
    int rc = sys_fallocate(fd, 0, offset, length) < 0 ? errno : 0;

    errno = saved;
    return rc;
}

ssize_t copy_file_range(int in, off_t *in_offset, int out, off_t *out_offset,
                        size_t count, unsigned int flags)
{
    return sys_copy_file_range(in, in_offset, out, out_offset, count, flags);
}

ssize_t sendfile(int out, int in, off_t *offset, size_t count)
{
    return sys_sendfile(out, in, offset, count);
}

int creat(const char *pathname, mode_t mode)
{
    return open(pathname, O_CREAT | O_WRONLY | O_TRUNC, mode);
}