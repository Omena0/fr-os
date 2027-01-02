/*
 * ucontext.h - what the third argument of a handler with SA_SIGINFO points to: the state of the
 * program where the signal came. What the handler changes there is what the program goes on with.
 * All of it has the layout of Linux.
 */
#ifndef UAPI_UCONTEXT_H
#define UAPI_UCONTEXT_H

#include <uapi/signal.h>

typedef long long greg_t;

/* The index of each register in gregs[]. */
enum {
    REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
    REG_RDI, REG_RSI, REG_RBP, REG_RBX, REG_RDX, REG_RAX, REG_RCX, REG_RSP, REG_RIP,
    REG_EFL,
    REG_CSGSFS,     /* CS in the low 16 bits, and SS in the high ones */
    REG_ERR,        /* for an exception: its error code, */
    REG_TRAPNO,     /* its number, */
    REG_OLDMASK,
    REG_CR2,        /* and the address that a page fault was about */
    NGREG
};

typedef greg_t gregset_t[NGREG];

/* The registers of the x87 and SSE, as FXSAVE stores them. */
struct _libc_fpstate {
    uint16_t cwd, swd, ftw, fop;
    uint64_t rip, rdp;
    uint32_t mxcsr, mxcr_mask;
    struct { uint16_t significand[4], exponent, reserved[3]; } _st[8];
    struct { uint32_t element[4]; } _xmm[16];
    uint32_t reserved[24];
};

typedef struct _libc_fpstate *fpregset_t;

typedef struct {
    gregset_t gregs;
    fpregset_t fpregs;
    uint64_t reserved[8];
} mcontext_t;

typedef struct ucontext_t {
    unsigned long uc_flags;
    struct ucontext_t *uc_link;
    stack_t uc_stack;           /* the alternate stack, and whether the program was on it */
    mcontext_t uc_mcontext;
    sigset_t uc_sigmask;
} ucontext_t;

#endif /* UAPI_UCONTEXT_H */
