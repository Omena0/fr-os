/*
 * uapi/syscall.h — the userspace syscall ABI.
 *
 * This header is the single source of truth for the kernel/userspace contract.
 * It is compiled into both the kernel dispatcher and libc, so a change to a
 * number, a signature, or a struct layout cannot land on one side only.
 *
 * Stability rules, enforced by convention here and by the numbering scheme:
 *
 *   - A number is assigned once and never reused, even if the syscall is
 *     deprecated.
 *   - Numbers are grouped by domain in fixed ranges. A gap inside a range is
 *     either a reserved or an unassigned number, never a reallocation.
 *   - Signatures are only ever extended by appending arguments or by adding
 *     flag bits, so a caller compiled against version 1.0 keeps working
 *     against a 1.N kernel.
 *   - Structs that cross the boundary carry an explicit `size` field so the
 *     kernel can accept both older and newer layouts.
 *
 * See docs/architecture/abi-stability.md for the full policy.
 */
#ifndef UAPI_SYSCALL_H
#define UAPI_SYSCALL_H

#include <uapi/mman.h>
#include <stdint.h>
#include <stddef.h>

/*
 * ABI version, encoded as MAJOR * 1000 + MINOR. A MAJOR bump permits breaking
 * changes and activates the compat dispatch table; a MINOR bump is additive.
 * The kernel publishes this to new processes through the ELF auxiliary vector
 * (AT_ABI_VERSION) and libc compares it at startup.
 */
#define KERNEL_ABI_VERSION 1000u
#define KERNEL_ABI_MAJOR   (KERNEL_ABI_VERSION / 1000u)
#define KERNEL_ABI_MINOR   (KERNEL_ABI_VERSION % 1000u)

/* --------------------------------------------------------------- numbers --- */
/*
 * The ranges are fixed. Each domain gets 32 numbers at a time so a domain can
 * grow without renumbering anything, and so a bad number from a confused
 * caller lands in an unmapped range and returns -ENOSYS rather than invoking
 * an unrelated handler.
 */
#define SYSCALL_DOMAIN_PROCESS     0u     /*   0 -  31 */
#define SYSCALL_DOMAIN_MEMORY      32u    /*  32 -  63 */
#define SYSCALL_DOMAIN_FILE        64u    /*  64 - 127 */
#define SYSCALL_DOMAIN_IPC        128u    /* 128 - 159 */
#define SYSCALL_DOMAIN_SOCKET     160u    /* 160 - 199 */
#define SYSCALL_DOMAIN_SCHED      200u    /* 200 - 231 */
#define SYSCALL_DOMAIN_FILE_MORE  232u    /* 232 - 255 */
#define SYSCALL_DOMAIN_SECURITY   256u    /* 256 - 287 */

/* Process management. */
#define SYS_fork          0u
#define SYS_execve        1u
#define SYS_exit          2u
#define SYS_exit_group    3u
#define SYS_wait4         4u
#define SYS_getpid        5u
#define SYS_getppid       6u
#define SYS_gettid        7u
#define SYS_clone         8u
#define SYS_kill          9u
#define SYS_getpgid      10u
#define SYS_setpgid      11u
#define SYS_setsid       12u
#define SYS_nanosleep    13u
#define SYS_clock_gettime 14u
#define SYS_getuid       15u
#define SYS_getgid       16u
#define SYS_arch_prctl   17u
#define SYS_uname        18u
#define SYS_sysinfo      19u
#define SYS_getrlimit    20u
#define SYS_setrlimit    21u
#define SYS_rt_sigaction 22u
#define SYS_rt_sigprocmask 23u
#define SYS_rt_sigpending 25u
#define SYS_rt_sigreturn 24u
#define SYS_set_tid_address 26u
#define SYS_thread_create  27u
/* 28 was get_tls_size. */
#define SYS_get_init_cmd   29u
#define SYS_tkill          30u
#define SYS_sigaltstack    31u

/* Memory management. */
#define SYS_mmap         32u
#define SYS_munmap       33u
#define SYS_mprotect     34u
#define SYS_brk          35u
#define SYS_madvise      36u
/* 37 was get_tls_base. */
#define SYS_mremap       38u
#define SYS_mlock        39u
#define SYS_munlock      40u
#define SYS_msync        41u

/* Relative-path resolution (openat/fstatat/...). */
#define AT_FDCWD            -100
#define AT_SYMLINK_NOFOLLOW 0x0100u
#define AT_REMOVEDIR        0x0200u
#define AT_EACCESS          0x0200u     /* for faccessat */
#define AT_EMPTY_PATH       0x1000u

/* fallocate modes. 0 reserves storage and makes the file longer if needed. */
#define FALLOC_FL_KEEP_SIZE  0x01u  /* do not change the size */
#define FALLOC_FL_PUNCH_HOLE 0x02u  /* give storage back; needs KEEP_SIZE */
#define FALLOC_FL_ZERO_RANGE 0x10u  /* zero it, and reserve storage */

/* tv_nsec for utimensat: the current time, and no change. */
#define UTIME_NOW     ((1L << 30) - 1)
#define UTIME_OMIT    ((1L << 30) - 2)
/* The latest time a file can have, in 2106. */
#define UTIME_MAX_SEC 0xffffffffL

/* Files. */
#define SYS_open         64u
#define SYS_close        65u
#define SYS_read         66u
#define SYS_write        67u
#define SYS_lseek        68u
#define SYS_fstat        69u
#define SYS_ioctl        70u
#define SYS_getdents     71u
#define SYS_dup          72u
#define SYS_fcntl        73u
#define SYS_dup3         74u
#define SYS_poll         75u
/* Path operations: assigned so libc and the tools can call them before the
 * kernel implements them. An unregistered number returns -ENOSYS and logs a
 * NOT IMPLEMENTED warning, which is how the coreutils tests find the gap. */
#define SYS_stat         76u
#define SYS_lstat        77u
#define SYS_access       78u
#define SYS_mkdir        79u
#define SYS_rmdir        80u
#define SYS_unlink       81u
#define SYS_rename       82u
#define SYS_chdir        83u
#define SYS_getcwd       84u
#define SYS_link         85u
#define SYS_symlink      86u
#define SYS_readlink     87u
#define SYS_chmod        88u
#define SYS_chown        89u
#define SYS_truncate     90u
#define SYS_ftruncate    91u
/* I/O multiplexing: same readiness model as poll(2), with a persistent
 * interest set for epoll. */
#define SYS_select       92u
#define SYS_ppoll        93u
#define SYS_epoll_create1 94u
#define SYS_epoll_ctl    95u
#define SYS_epoll_wait   96u
/* fd-based file metadata: fchmod/fchown act on an open descriptor's inode. */
#define SYS_fchmod       97u
#define SYS_fchown       98u
#define SYS_fchdir       99u
#define SYS_fstatat      100u
#define SYS_openat       101u
#define SYS_pread        102u
#define SYS_pwrite       103u
#define SYS_readv        104u
#define SYS_writev       105u
#define SYS_mkdirat      106u
#define SYS_unlinkat     107u
#define SYS_renameat     108u
#define SYS_preadv       109u
#define SYS_pwritev      110u
#define SYS_fsync        111u
#define SYS_fdatasync    112u
#define SYS_sync         113u
#define SYS_epoll_pwait  114u
#define SYS_pselect      115u
#define SYS_utimensat    116u
#define SYS_fallocate    117u
#define SYS_copy_file_range 118u
#define SYS_sendfile     119u
#define SYS_statfs       120u
#define SYS_fstatfs      121u
#define SYS_mount        122u
#define SYS_umount2      123u
#define SYS_umask        124u
#define SYS_faccessat    125u
#define SYS_fchmodat     126u
#define SYS_fchownat     127u

/* access(2) mode bits. */
#define F_OK    0
#define X_OK    1
#define W_OK    2
#define R_OK    4

/* poll(2). */
struct pollfd {
    int   fd;
    short events;
    short revents;
};

#define POLLIN    0x001
#define POLLPRI   0x002
#define POLLOUT   0x004
#define POLLERR   0x008
#define POLLHUP   0x010
#define POLLNVAL  0x020
#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200
#define POLLRDHUP  0x2000

/* select(2): a fixed-size fd bitmap (1024 descriptors fits one page in user
 * space and keeps the copy to the kernel to a single page). */
typedef struct {
    unsigned long fds_bits[16];   /* 16 * 64 = 1024 bits */
} fd_set;

#define FD_SETSIZE    1024
#define FD_ZERO(set)  do { __builtin_memset((set), 0, sizeof(fd_set)); } while (0)
#define FD_CLR(fd, set) \
    do { ((set)->fds_bits[(fd) / (sizeof(unsigned long) * 8)]) &= \
              ~(1UL << ((fd) % (sizeof(unsigned long) * 8))); } while (0)
#define FD_ISSET(fd, set) \
    (((set)->fds_bits[(fd) / (sizeof(unsigned long) * 8)]) & \
        (1UL << ((fd) % (sizeof(unsigned long) * 8))))
#define FD_SET(fd, set) \
    do { ((set)->fds_bits[(fd) / (sizeof(unsigned long) * 8)]) |= \
              (1UL << ((fd) % (sizeof(unsigned long) * 8))); } while (0)

/* epoll(2). The instance is a kernel object reachable as an fd; the epoll_
 * events above are the same bits as POLL*, with the data word attached. */
#define EPOLLIN   POLLIN
#define EPOLLPRI  POLLPRI
#define EPOLLOUT  POLLOUT
#define EPOLLERR  POLLERR
#define EPOLLHUP  POLLHUP
#define EPOLLRDNORM POLLRDNORM
#define EPOLLRDBAND POLLRDBAND
#define EPOLLWRNORM POLLWRNORM
#define EPOLLWRBAND POLLWRBAND
#define EPOLLRDHUP  POLLRDHUP

/* How to report, rather than what. EPOLLWAKEUP and EPOLLEXCLUSIVE are hints that are
 * accepted and have no effect. */
#define EPOLLEXCLUSIVE (1u << 28)
#define EPOLLWAKEUP    (1u << 29)
#define EPOLLONESHOT   (1u << 30)
#define EPOLLET        (1u << 31)

#define EPOLL_CLOEXEC  O_CLOEXEC

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

typedef union epoll_data {
    void    *ptr;
    int      fd;
    uint32_t u32;
    uint64_t u64;
} epoll_data_t;

/* Packed as on Linux x86-64. */
struct epoll_event {
    uint32_t     events;
    epoll_data_t data;
} __attribute__((packed));

/* Vectored I/O (readv/writev). */
struct iovec {
    void *iov_base;
    size_t iov_len;
};
#define IOV_MAX 1024

/* eventfd(2). */
#define EFD_SEMAPHORE 0x0001u
#define EFD_CLOEXEC   O_CLOEXEC
#define EFD_NONBLOCK  O_NONBLOCK

/* timerfd(2). */
#define TFD_TIMER_ABSTIME 0x0001u
#define TFD_TIMER_CANCEL_ON_SET 0x0002u   /* a read fails with ECANCELED after somebody set the clock */
#define TFD_CLOEXEC       O_CLOEXEC
#define TFD_NONBLOCK      O_NONBLOCK

/* signalfd(2). */
#define SFD_CLOEXEC       O_CLOEXEC
#define SFD_NONBLOCK      O_NONBLOCK

/* IPC. */
#define SYS_pipe        128u
#define SYS_pipe2       129u
#define SYS_futex       130u
#define SYS_rt_sigqueueinfo 134u

/* Audio. */
#define SYS_audio_write     131u
#define SYS_audio_stop      132u
#define SYS_audio_set_format 133u
/* Event-loop file descriptors. */
#define SYS_eventfd2      135u
#define SYS_timerfd_create 136u
#define SYS_timerfd_settime 137u
#define SYS_timerfd_gettime 138u
#define SYS_signalfd4     139u
/* Process calls; their own range (0-31) is full. */
#define SYS_waitid        140u
#define SYS_rt_sigsuspend 141u
#define SYS_rt_sigtimedwait 142u
#define SYS_setitimer     143u
#define SYS_getitimer     144u
#define SYS_clock_nanosleep 145u
#define SYS_timer_create  146u
#define SYS_timer_settime 147u
#define SYS_timer_gettime 148u
#define SYS_timer_getoverrun 149u
#define SYS_timer_delete  150u
#define SYS_getrusage     151u
#define SYS_set_robust_list 152u
#define SYS_get_robust_list 153u

/* Sockets. */
#define SYS_socket      160u

/* Scheduling. */
#define SYS_sched_yield 200u
#define SYS_getcpu      201u
#define SYS_gfx_info    202u
#define SYS_gfx_present 203u
#define SYS_screen_claim  204u
#define SYS_screen_release 205u
#define SYS_shutdown        206u
#define SYS_mouse_info      207u
#define SYS_kbd_typematic   208u
#define SYS_kbd_state       209u
#define SYS_clock_settime   210u
#define SYS_clock_adjtime   211u    /* uapi/timex.h */

/* More about files: 64 - 127 are all in use. */
#define SYS_mknodat     232u

/* Security, and settings of a process. */
#define SYS_prctl       256u
#define SYS_init_module   257u
#define SYS_finit_module  258u
#define SYS_delete_module 259u
#define SYS_getresuid    260u
#define SYS_getresgid    261u
#define SYS_setuid       262u
#define SYS_setgid       263u
#define SYS_setresuid    264u
#define SYS_setresgid    265u
#define SYS_getgroups    266u
#define SYS_setgroups    267u
#define SYS_getsid       268u
#define SYS_getrandom    269u
#define SYS_prlimit      270u
#define SYS_setfsuid     271u
#define SYS_setfsgid     272u

/* Flags of getrandom(2). There always are enough random numbers, so they change nothing. */
#define GRND_NONBLOCK    0x1u
#define GRND_RANDOM      0x2u

/* How many groups a process can be in, besides the one that new files get. */
#define NGROUPS_MAX      32

/* Highest number the kernel will accept before returning -ENOSYS without
 * consulting the dispatch table. Bounds-checking this is what keeps a garbage
 * RAX from becoming an arbitrary function-pointer call. */
#define SYSCALL_MAX     288u

/* --------------------------------------------- thread-local storage ------- */

/*
 * arch_prctl(code, addr) — per-thread register control.
 *
 * The code values are Linux's, deliberately: a libc that already knows how to
 * establish a thread pointer for a static x86-64 binary (glibc's
 * __libc_setup_tls, and anything ported from it) calls exactly this and works
 * against this kernel unmodified. The numbering scheme above does not apply to
 * the second argument, which is an operation selector from a different
 * namespace, and inventing private values for it would buy nothing but a
 * porting exercise.
 */
#define ARCH_SET_GS  0x1001
#define ARCH_SET_FS  0x1002
#define ARCH_GET_FS  0x1003
#define ARCH_GET_GS  0x1004

/* ------------------------------------------------------------- structures -- */

struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

struct timeval {
    int64_t tv_sec;
    int64_t tv_usec;
};

/* Clocks. The numbers are the ones of Linux. Only the two CPU-time clocks are not
 * served by the kernel. */
#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_BOOTTIME           7

/* For clock_nanosleep and timer_settime: the time is one of the clock, not from now. */
#define TIMER_ABSTIME 1

/* setitimer(2). The last two count CPU time of the process: in the program, and also in the
 * kernel. They send SIGVTALRM and SIGPROF, on a tick of 10 ms. */
#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2

struct itimerval {
    struct timeval it_interval;
    struct timeval it_value;
};

struct itimerspec {
    struct timespec it_interval;
    struct timespec it_value;
};

/* Enough for the stat fields this kernel actually maintains, with `size` so a
 * future libc can pass a larger struct and have the kernel fill what it knows
 * without a new syscall number. */
struct kstat {
    uint64_t size;        /* total size in bytes */
    uint64_t blksize;     /* preferred I/O block size */
    uint64_t blocks;      /* blocks occupied (512-byte units) */
    uint64_t ino;         /* inode number */
    uint32_t mode;        /* file type and permission bits */
    uint32_t nlink;       /* hard link count */
    uint32_t uid;         /* owning user */
    uint32_t gid;         /* owning group */
    int64_t  atime_sec;
    uint64_t atime_nsec;
    int64_t  mtime_sec;
    uint64_t mtime_nsec;
    int64_t  ctime_sec;
    uint64_t ctime_nsec;
    uint64_t rdev;        /* device number (uapi/device.h) of a device */
    uint64_t dev;         /* device number of the filesystem it is on */
};

/* Directory entry returned by SYS_getdents. `d_off` is the cookie to pass back
 * to resume iteration, matching the POSIX readdir contract rather than
 * requiring a cursor object. */
struct kdirent {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    uint8_t  d_namlen;
    char     d_name[];
};

/* clone(2) flags. Kept compatible with the widely-deployed Linux values so
 * ported pthreads implementations work unmodified. */
#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_THREAD         0x00010000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_CHILD_SETTID   0x01000000

/* open(2) flags. */
#define O_RDONLY    0x0
#define O_WRONLY    0x1
#define O_RDWR      0x2
#define O_ACCMODE   0x3
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_NOCTTY    0x100
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_NONBLOCK  0x800
#define O_DIRECTORY 0x10000
#define O_CLOEXEC   0x80000

/* fcntl commands (the subset this kernel implements). */
#define F_DUPFD          0
#define F_GETFD          1
#define F_SETFD          2
#define F_GETFL          3
#define F_SETFL          4
#define F_DUPFD_CLOEXEC  1030
#define FD_CLOEXEC       1

/* ioctl request encoding: direction, size, type, number. */
#define IOC_NRBITS   8
#define IOC_TYPEBITS 8
#define IOC_SIZEBITS 14

#define IOC_NRSHIFT   0
#define IOC_TYPESHIFT (IOC_NRSHIFT + IOC_NRBITS)
#define IOC_SIZESHIFT (IOC_TYPESHIFT + IOC_TYPEBITS)
#define IOC_DIRSHIFT  (IOC_SIZESHIFT + IOC_SIZEBITS)

#define IOC_NONE  0U
#define IOC_WRITE 1U
#define IOC_READ  2U

#define _IOC(dir, type, nr, size) \
    (((dir) << IOC_DIRSHIFT) | ((type) << IOC_TYPESHIFT) | \
     ((nr) << IOC_NRSHIFT) | ((size) << IOC_SIZESHIFT))

#define _IOR(type, nr, size) _IOC(IOC_READ,  type, nr, sizeof(size))
#define _IOW(type, nr, size) _IOC(IOC_WRITE, type, nr, sizeof(size))
#define _IOWR(type, nr, size) _IOC(IOC_READ | IOC_WRITE, type, nr, sizeof(size))

/* Terminal ioctls, matching the widely-used Linux numbers so existing
 * terminal libraries work. */
#define TIOCGWINSZ   _IOR('t', 104, struct winsize)
#define TIOCSWINSZ   _IOW('t', 103, struct winsize)
#define TCGETS       _IOR('t', 16, struct termios)
#define TCSETS       _IOW('t', 17, struct termios)
#define TCSETSW      _IOW('t', 18, struct termios)
#define TCSETSF      _IOW('t', 19, struct termios)
#define TIOCGPGRP    _IOR('t', 54, int)
#define TIOCSPGRP    _IOW('t', 55, int)
#define TIOCSTI      _IOW('t', 114, char)     /* type one byte into the terminal */
#define TCFLSH       _IOW('t', 20, int)       /* discard a queue; TCIFLUSH, ... */
#define TCXONC       _IOW('t', 21, int)       /* stop and start output; TCOOFF, ... */
#define FIONREAD     _IOR('t', 27, int)       /* bytes that a read would return */
#define TIOCINQ      FIONREAD
#define TIOCSCTTY    _IOW('t', 56, int)       /* make it the controlling terminal */
#define TIOCNOTTY    _IOC(IOC_NONE, 't', 57, 0) /* give the controlling terminal up */
#define TIOCGSID     _IOR('t', 58, int)       /* the session it controls */

/* Pseudo-terminals. These are for the master, which passes the others on. */
#define TIOCGPTN     _IOR('t', 48, unsigned int)  /* its number, N in /dev/pts/N */
#define TIOCSPTLCK   _IOW('t', 49, int)       /* lock or unlock the slave */
#define TIOCGPTLCK   _IOR('t', 59, int)
#define TIOCGPTPEER  _IOC(IOC_NONE, 't', 65, 0) /* open the slave, with these flags */

/* What TCFLSH and tcflush() discard. */
#define TCIFLUSH  0
#define TCOFLUSH  1
#define TCIOFLUSH 2

/* What TCXONC and tcflow() do. */
#define TCOOFF 0    /* stop output */
#define TCOON  1    /* start it again */
#define TCIOFF 2    /* type VSTOP at the other end */
#define TCION  3    /* type VSTART there */

/* c_cc indices, Linux numbering. A character of 0 is switched off. */
#define VINTR    0
#define VQUIT    1
#define VERASE   2
#define VKILL    3
#define VEOF     4
#define VTIME    5
#define VMIN     6
#define VSTART   8
#define VSTOP    9
#define VSUSP    10
#define VEOL     11
#define VREPRINT 12
#define VWERASE  14
#define VLNEXT   15
#define VEOL2    16
#define NCCS     32

#define _POSIX_VDISABLE 0

/* c_iflag. The first group is about errors on a serial line, which no terminal
 * here reports. */
#define IGNBRK  0x0001u
#define BRKINT  0x0002u
#define IGNPAR  0x0004u
#define PARMRK  0x0008u
#define INPCK   0x0010u
#define ISTRIP  0x0020u
#define INLCR   0x0040u
#define IGNCR   0x0080u
#define ICRNL   0x0100u
#define IXON    0x0400u
#define IXANY   0x0800u
#define IXOFF   0x1000u
#define IMAXBEL 0x2000u
#define IUTF8   0x4000u
/* c_oflag. */
#define OPOST   0x0001u
#define ONLCR   0x0004u
#define OCRNL   0x0008u
#define ONOCR   0x0010u
#define ONLRET  0x0020u
#define TABDLY  0x1800u
#define TAB0    0x0000u
#define TAB3    0x1800u     /* print tabs as spaces */
#define XTABS   TAB3
/* c_cflag. */
#define CSIZE   0x0030u
#define CS5     0x0000u
#define CS6     0x0010u
#define CS7     0x0020u
#define CS8     0x0030u
#define CSTOPB  0x0040u
#define CREAD   0x0080u
#define PARENB  0x0100u
#define PARODD  0x0200u
#define HUPCL   0x0400u
#define CLOCAL  0x0800u
/* The speed is part of c_cflag. It is stored, and means nothing to the terminals
 * here. */
#define CBAUD   0x100fu
#define B0      0x0000u
#define B1200   0x0009u
#define B2400   0x000bu
#define B4800   0x000cu
#define B9600   0x000du
#define B19200  0x000eu
#define B38400  0x000fu
#define B57600  0x1001u
#define B115200 0x1002u
/* c_lflag. */
#define ISIG    0x0001u
#define ICANON  0x0002u
#define ECHO    0x0008u
#define ECHOE   0x0010u
#define ECHOK   0x0020u
#define ECHONL  0x0040u
#define NOFLSH  0x0080u
#define TOSTOP  0x0100u
#define ECHOCTL 0x0200u
#define ECHOKE  0x0800u
#define IEXTEN  0x8000u

struct winsize {
    uint16_t ws_row, ws_col;
    uint16_t ws_xpixel, ws_ypixel;
};

struct termios {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t  c_line;
    uint8_t  c_cc[NCCS];
};

/*
 * futex(word, operation, value, timeout, word2, value3), with these operations. The timeout of
 * FUTEX_WAIT is a time from now, and that of FUTEX_WAIT_BITSET a time of CLOCK_MONOTONIC, or of
 * CLOCK_REALTIME with FUTEX_CLOCK_REALTIME. For the two that requeue, it is the number of
 * tasks to move to word2.
 */
#define FUTEX_WAIT            0u
#define FUTEX_WAKE            1u
#define FUTEX_REQUEUE         3u
#define FUTEX_CMP_REQUEUE     4u    /* only if the word is value3 */
#define FUTEX_WAIT_BITSET     9u
#define FUTEX_WAKE_BITSET     10u   /* the tasks with a bit in common with value3 */
#define FUTEX_PRIVATE_FLAG    128u
#define FUTEX_CLOCK_REALTIME  256u
#define FUTEX_BITSET_MATCH_ANY 0xFFFFFFFFu
#define FUTEX_WAIT_PRIVATE    (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE    (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)
#define FUTEX_REQUEUE_PRIVATE (FUTEX_REQUEUE | FUTEX_PRIVATE_FLAG)
#define FUTEX_CMP_REQUEUE_PRIVATE (FUTEX_CMP_REQUEUE | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAIT_BITSET_PRIVATE (FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_BITSET_PRIVATE (FUTEX_WAKE_BITSET | FUTEX_PRIVATE_FLAG)

/*
 * Locks that are given up when the thread which has them ends: set_robust_list(head, size) says
 * where the list of them is. The word of such a lock is the id of the thread, and perhaps
 * FUTEX_WAITERS. The kernel changes it to FUTEX_OWNER_DIED and wakes one task.
 */
#define FUTEX_WAITERS         0x80000000u
#define FUTEX_OWNER_DIED      0x40000000u
#define FUTEX_TID_MASK        0x3FFFFFFFu

struct robust_list {
    struct robust_list *next;           /* in a circle that includes the head */
};

struct robust_list_head {
    struct robust_list list;
    long futex_offset;                  /* from an entry to its word */
    struct robust_list *list_op_pending; /* that the thread is about to take or drop */
};

/* Auxiliary vector entries published to new processes. */
#define AT_NULL   0u
#define AT_IGNORE 1u
#define AT_EXECFD 2u
#define AT_PHDR   3u
#define AT_PHNUM  4u
#define AT_PAGESZ 6u
#define AT_BASE   7u
#define AT_ENTRY  9u
#define AT_UID    11u
#define AT_EUID   12u
#define AT_GID    13u
#define AT_EGID   14u
#define AT_SECURE 23u    /* the program has more rights than whoever started it */
#define AT_RANDOM 25u
#define AT_ABI_VERSION 31u

#endif /* UAPI_SYSCALL_H */
