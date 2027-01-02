/*
 * signal_frame.h - the registers of a program that gets a signal. Private to proc/.
 */
#ifndef SIGNAL_FRAME_H
#define SIGNAL_FRAME_H

#include <types.h>
#include <uapi/ucontext.h>

struct task;

/* Where the registers are until the program goes on, by their index in gregs[]. That is in a
 * struct syscall_regs or a struct interrupt_frame, whose fields have the same names. */
struct sig_regs {
    u64 *at[REG_EFL + 1];
    bool restart;       /* the call returned -ERESTARTSYS */
    u64 number;         /* and this is its system call number */
};

#define SIG_REGS_OF(from) {                                                   \
    [REG_R8] = &(from)->r8, [REG_R9] = &(from)->r9, [REG_R10] = &(from)->r10, \
    [REG_R11] = &(from)->r11, [REG_R12] = &(from)->r12, [REG_R13] = &(from)->r13, \
    [REG_R14] = &(from)->r14, [REG_R15] = &(from)->r15, [REG_RDI] = &(from)->rdi, \
    [REG_RSI] = &(from)->rsi, [REG_RBP] = &(from)->rbp, [REG_RBX] = &(from)->rbx, \
    [REG_RDX] = &(from)->rdx, [REG_RAX] = &(from)->rax, [REG_RCX] = &(from)->rcx, \
    [REG_RSP] = &(from)->rsp, [REG_RIP] = &(from)->rip, [REG_EFL] = &(from)->rflags }

/* Let the program go on in the handler, which returns to where it is now with the signal mask
 * `mask`. False if there is no room on the stack. */
bool signal_frame_push(const struct task *t, int sig, const struct kernel_sigaction *ka,
                       const struct siginfo_t *info, u64 mask, struct sig_regs *r);

#endif /* SIGNAL_FRAME_H */
