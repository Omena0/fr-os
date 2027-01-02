/*
 * unistd.h — POSIX unistd.
 *
 * This header pulls in the kernel ABI for the system calls libc actually
 * makes on behalf of the program, plus the standard typedefs and the small
 * set of wrappers libc provides.
 */
#ifndef UNISTD_H
#define UNISTD_H

#include <stddef.h>
#include <sys/types.h>
#include <uapi/syscall.h>

/* Also in stdio.h. */
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Which POSIX this follows, and what of its options there is. See also sysconf(). */
#define _POSIX_VERSION           200809L
#define _POSIX2_VERSION          200809L
#define _POSIX_JOB_CONTROL       1
#define _POSIX_SAVED_IDS         1
#define _POSIX_TIMERS            200809L
#define _POSIX_MAPPED_FILES      200809L
#define _POSIX_FSYNC             200809L
#define _POSIX_REALTIME_SIGNALS  200809L

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#ifndef R_OK
#define R_OK 4
#define W_OK 2
#define X_OK 1
#define F_OK 0
#endif

extern int    write(int fd, const void *buf, size_t count);
extern int    read(int fd, void *buf, size_t count);
extern ssize_t readv(int fd, const struct iovec *iov, int iovcnt);
extern ssize_t writev(int fd, const struct iovec *iov, int iovcnt);
extern ssize_t preadv(int fd, const struct iovec *iov, int iovcnt,
                      off_t offset);
extern ssize_t pwritev(int fd, const struct iovec *iov, int iovcnt,
                       off_t offset);
extern ssize_t pread(int fd, void *buf, size_t count, off_t offset);
extern ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
extern int    close(int fd);
extern int    open(const char *pathname, int flags, ...);
extern int    openat(int dirfd, const char *pathname, int flags, ...);
extern int    creat(const char *pathname, mode_t mode);
extern off_t  lseek(int fd, off_t offset, int whence);
extern int    fsync(int fd);
extern int    fdatasync(int fd);
extern void   sync(void);
extern int    ftruncate(int fd, off_t length);
/* Copy between two regular files inside the kernel. An offset that is NULL means the
 * position of the descriptor, otherwise it is used and updated. `flags` is 0. */
extern ssize_t copy_file_range(int in, off_t *in_offset, int out,
                               off_t *out_offset, size_t count,
                               unsigned int flags);
extern int    isatty(int fd);
extern char  *ttyname(int fd);
extern int    ttyname_r(int fd, char *buf, size_t size);
extern char  *getpass(const char *prompt);          /* without showing it, or NULL */
extern char  *ctermid(char *buf);
#define L_ctermid 9
extern int    unlink(const char *pathname);
extern int    unlinkat(int dirfd, const char *pathname, int flags);
extern int    rmdir(const char *pathname);
extern int    rename(const char *oldpath, const char *newpath);
extern int    renameat(int olddirfd, const char *oldpath, int newdirfd,
                       const char *newpath);
extern int    link(const char *oldpath, const char *newpath);
extern int    symlink(const char *target, const char *linkpath);
extern ssize_t readlink(const char *path, char *buf, size_t bufsiz);
extern int    access(const char *pathname, int mode);
extern int    faccessat(int dirfd, const char *path, int mode, int flags);
extern int    eaccess(const char *path, int mode);  /* for the effective user */
extern unsigned int sleep(unsigned int seconds);
extern int    usleep(useconds_t usec);
extern int    nanosleep(const struct timespec *req, struct timespec *rem);
extern unsigned int alarm(unsigned int seconds);
extern int    pause(void);

extern long   getauxval(long type);
extern int    getpagesize(void);
extern int    getdtablesize(void);
extern int    gethostname(char *name, size_t size);
extern char  *getlogin(void);           /* who uses this terminal, or NULL */
extern int    getlogin_r(char *name, size_t size);
extern void   swab(const void *from, void *to, ssize_t n);  /* each two bytes the other way */
extern int    brk(void *end);
extern void  *sbrk(intptr_t by);
extern pid_t  getpid(void);
extern pid_t  getpgrp(void);
extern pid_t  getpgid(pid_t pid);
extern int    setpgid(pid_t pid, pid_t pgid);
extern int    setpgrp(void);             /* a group of its own */
extern pid_t  setsid(void);
extern pid_t  getsid(pid_t pid);
extern pid_t  getppid(void);
extern pid_t  gettid(void);
extern uid_t  getuid(void);
extern uid_t  geteuid(void);
extern gid_t  getgid(void);
extern gid_t  getegid(void);
extern int    setuid(uid_t uid);
extern int    setgid(gid_t gid);
extern int    seteuid(uid_t uid);
extern int    setegid(gid_t gid);
extern int    setreuid(uid_t real, uid_t effective);
extern int    setregid(gid_t real, gid_t effective);
/* The third one is that which the process can go back to. */
extern int    getresuid(uid_t *real, uid_t *effective, uid_t *saved);
extern int    getresgid(gid_t *real, gid_t *effective, gid_t *saved);
extern int    setresuid(uid_t real, uid_t effective, uid_t saved);
extern int    setresgid(gid_t real, gid_t effective, gid_t saved);
extern int    getgroups(int size, gid_t *list);     /* size 0: only how many */

extern int    dup(int oldfd);
extern int    dup2(int oldfd, int newfd);
extern int    dup3(int oldfd, int newfd, int flags);
extern int    pipe(int pipefd[2]);
extern int    pipe2(int pipefd[2], int flags);

/* Any system call, by its number in sys/syscall.h. Those are not the ones of Linux. */
extern long   syscall(long number, ...);

extern pid_t  fork(void);
/* The parent waits, and the child uses its memory, until that calls execve() or _exit(). It may do
 * nothing else of note, and is faster than after fork() if the parent has much memory. */
extern pid_t  vfork(void);
extern int    execve(const char *path, char *const argv[], char *const envp[]);
extern int    execv(const char *path, char *const argv[]);
extern int    execvp(const char *file, char *const argv[]);
/* The same with the arguments in the call, and NULL after them. */
extern int    execl(const char *path, const char *first, ...);
extern int    execlp(const char *file, const char *first, ...);
extern int    execle(const char *path, const char *first, ...);   /* then envp */
extern int    execvpe(const char *file, char *const argv[], char *const envp[]);
/* waitpid, wait4 and waitid. */
#include <sys/wait.h>

extern void    _exit(int status) __attribute__((noreturn));

extern int    chdir(const char *path);
extern int    fchdir(int fd);
extern char   *getcwd(char *buf, size_t size);
extern int    truncate(const char *path, off_t length);

/* Limits of the system. Returns -1, and leaves errno alone, for what has none. */
extern long   sysconf(int name);
extern long   pathconf(const char *path, int name);
extern long   fpathconf(int fd, int name);

/* A text about the system. Returns the size it needs, or 0. */
extern size_t confstr(int name, char *buf, size_t size);

enum {
    _SC_PAGESIZE, _SC_NPROCESSORS_ONLN, _SC_NPROCESSORS_CONF, _SC_PHYS_PAGES, _SC_AVPHYS_PAGES,
    _SC_CHILD_MAX, _SC_PID_MAX, _SC_OPEN_MAX, _SC_CLK_TCK, _SC_HOST_NAME_MAX,
    _SC_LOGIN_NAME_MAX, _SC_TTY_NAME_MAX, _SC_ARG_MAX, _SC_NGROUPS_MAX, _SC_LINE_MAX,
    _SC_IOV_MAX, _SC_SYMLOOP_MAX, _SC_GETPW_R_SIZE_MAX, _SC_GETGR_R_SIZE_MAX, _SC_VERSION,
    _SC_2_VERSION, _SC_JOB_CONTROL, _SC_SAVED_IDS, _SC_THREADS, _SC_MAPPED_FILES, _SC_FSYNC,
    _SC_MONOTONIC_CLOCK, _SC_TIMERS, _SC_REALTIME_SIGNALS, _SC_REGEXP, _SC_SHELL,
    _SC_THREAD_STACK_MIN, _SC_ATEXIT_MAX, _SC_BC_BASE_MAX, _SC_BC_DIM_MAX, _SC_BC_SCALE_MAX,
    _SC_BC_STRING_MAX, _SC_COLL_WEIGHTS_MAX, _SC_EXPR_NEST_MAX, _SC_RE_DUP_MAX,
    _SC_PAGE_SIZE = _SC_PAGESIZE,
};

enum {
    _PC_LINK_MAX, _PC_MAX_CANON, _PC_MAX_INPUT, _PC_NAME_MAX, _PC_PATH_MAX, _PC_PIPE_BUF,
    _PC_CHOWN_RESTRICTED, _PC_NO_TRUNC, _PC_VDISABLE, _PC_SYMLINK_MAX,
};

enum { _CS_PATH = 1 };

extern int getcpu(unsigned *cpu, unsigned *node);

/* Options of a program; getopt.h has more. */
extern char *optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char *const argv[], const char *optstring);

#ifdef __cplusplus
}
#endif

#endif /* UNISTD_H */