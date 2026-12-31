/*
 * ipc.h - the system calls of this folder, for the table in proc/syscall.c.
 */
#ifndef IPC_H
#define IPC_H

struct syscall_regs;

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

#endif /* IPC_H */
