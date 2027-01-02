/*
 * uapi/signal.h — signal numbers, dispositions and the mask ABI.
 *
 * Numbers are the Linux x86_64 ones, so the standard names mean what programs
 * expect. 1..31 are the classic signals; 32..64 are accepted as real-time
 * numbers.
 *
 * struct kernel_sigaction is four machine words. libc's struct sigaction has
 * the same layout with a typed handler, and sigaction() converts between the
 * two, so the kernel never sees a C function type.
 */
#ifndef UAPI_SIGNAL_H
#define UAPI_SIGNAL_H

#include <stdint.h>
#include <stddef.h>

#define NSIG 65

#define SIGHUP      1
#define SIGINT      2
#define SIGQUIT     3
#define SIGILL      4
#define SIGTRAP     5
#define SIGABRT     6
#define SIGBUS      7
#define SIGFPE      8
#define SIGKILL     9
#define SIGUSR1    10
#define SIGSEGV    11
#define SIGUSR2    12
#define SIGPIPE    13
#define SIGALRM    14
#define SIGTERM    15
#define SIGSTKFLT  16
#define SIGCHLD    17
#define SIGCONT    18
#define SIGSTOP    19
#define SIGTSTP    20
#define SIGTTIN    21
#define SIGTTOU    22
#define SIGURG     23
#define SIGXCPU    24
#define SIGXFSZ    25
#define SIGVTALRM  26
#define SIGPROF    27
#define SIGWINCH   28
#define SIGIO      29
#define SIGPWR     30
#define SIGSYS     31

/* Real-time signals. Linux-compatible range: 32..64, with NSIG == 65. */
#define SIGRTMIN   32
#define SIGRTMAX   64

/* Dispositions that are not a function address. */
#define SIGACT_DFL 0
#define SIGACT_IGN 1

/* sa_flags. */
#define SA_NOCLDSTOP  0x00000001u
#define SA_NOCLDWAIT  0x00000002u
#define SA_SIGINFO    0x00000004u
#define SA_RESTORER   0x04000000u
#define SA_ONSTACK    0x08000000u
#define SA_RESTART    0x10000000u
#define SA_NODEFER    0x40000000u
#define SA_RESETHAND  0x80000000u

/* how, for rt_sigprocmask. */
#define SIG_BLOCK    0
#define SIG_UNBLOCK  1
#define SIG_SETMASK  2

typedef uint64_t sigset_t;

struct kernel_sigaction {
    uint64_t sa_handler;
    uint64_t sa_flags;
    uint64_t sa_restorer;
    uint64_t sa_mask;
};

/* sigaltstack(2). Mirrors Linux's stack_t layout so ported libc works. */
#define SS_ONSTACK  1u
#define SS_DISABLE  2u

/* The minimum and default signal stack sizes from <signal.h>/<bits/sigstack.h>. */
#define MINSIGSTKSZ 4096u
#define SIGSTKSZ    8192u

struct sigaltstack {
    void    *ss_sp;
    int      ss_flags;
    size_t   ss_size;
};

typedef struct sigaltstack stack_t;

/* Codes for siginfo_t.si_code. */
#define SI_USER     0      /* kill(2), raise(2) */
#define SI_QUEUE    -1     /* rt_sigqueueinfo / sigqueue */
#define SI_TIMER    -2     /* a timer of timer_create(2) */
#define SI_TKILL    -6     /* tkill(2) */
#define SI_KERNEL   0x80   /* the kernel, for example alarm(2) */

/* si_code for SIGCHLD information, as waitid(2) returns it. */
#define CLD_EXITED    1    /* si_status is the exit code */
#define CLD_KILLED    2    /* si_status is the signal, here and below */
#define CLD_DUMPED    3
#define CLD_TRAPPED   4
#define CLD_STOPPED   5
#define CLD_CONTINUED 6

/* For exceptions, where si_addr says which address. That is where the access went for SIGSEGV and
 * SIGBUS, and the instruction for the others. */
#define ILL_ILLOPN    2    /* no such instruction */
#define FPE_INTDIV    1    /* an integer divided by 0, or a quotient that does not fit */
#define FPE_INTOVF    2
#define FPE_FLTDIV    3
#define FPE_FLTOVF    4
#define FPE_FLTUND    5
#define FPE_FLTRES    6    /* not exact */
#define FPE_FLTINV    7    /* no meaning, such as 0/0 */
#define SEGV_MAPERR   1    /* nothing is mapped there */
#define SEGV_ACCERR   2    /* the protection does not allow it */
#define BUS_ADRALN    1    /* not aligned */
#define BUS_ADRERR    2    /* the file ends before it */
#define BUS_OBJERR    3    /* the disk has an error */
#define TRAP_BRKPT    1
#define TRAP_TRACE    2

union sigval {
    int   sival_int;
    void *sival_ptr;
};

struct siginfo_t {
    int      si_signo;   /* signal number */
    int      si_errno;   /* errno value, if any */
    int      si_code;    /* SI_*, or CLD_* for SIGCHLD */
    union {
        int  si_pid;     /* sending process id, or the child's */
        int  si_timerid; /* SI_TIMER */
    };
    int      si_uid;     /* real uid of the sender */
    int      si_overrun; /* SI_TIMER: see timer_getoverrun() */
    union {
        union sigval si_value;  /* sigqueue, or set for the timer */
        int si_status;   /* SIGCHLD: exit code or signal, by si_code */
        void *si_addr;   /* an exception */
    };
};

/* How timer_create(2) reports an expiry. SIGEV_THREAD calls a function in a new thread, and is
 * made by the libc from SIGEV_THREAD_ID, which sends the signal to one thread. */
#define SIGEV_SIGNAL 0
#define SIGEV_NONE   1
#define SIGEV_THREAD 2
#define SIGEV_THREAD_ID 4

struct sigevent {
    union sigval sigev_value;
    int          sigev_signo;
    int          sigev_notify;
    union {
        int      sigev_notify_thread_id;
        struct {
            void (*sigev_notify_function)(union sigval value);
            void *sigev_notify_attributes;      /* a pthread_attr_t, or NULL */
        };
    };
};

/* signalfd(2). A read returns one of these for every signal it takes. The layout is
 * the one of Linux. */
struct signalfd_siginfo {
    uint32_t ssi_signo;
    int32_t  ssi_errno;
    int32_t  ssi_code;
    uint32_t ssi_pid;
    uint32_t ssi_uid;
    int32_t  ssi_fd;
    uint32_t ssi_tid;       /* the timer, for SI_TIMER */
    uint32_t ssi_band;
    uint32_t ssi_overrun;
    uint32_t ssi_trapno;
    int32_t  ssi_status;
    int32_t  ssi_int;
    uint64_t ssi_ptr;
    uint64_t ssi_utime;
    uint64_t ssi_stime;
    uint64_t ssi_addr;
    uint8_t  pad[48];
};

_Static_assert(sizeof(struct signalfd_siginfo) == 128, "part of the ABI");

#endif /* UAPI_SIGNAL_H */
