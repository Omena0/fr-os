/*
 * syscalls.h - the system calls of this folder, for the table in syscall.c.
 */
#ifndef SYSCALLS_H
#define SYSCALLS_H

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

/* timerfd.c */
long sc_timerfd_create(struct syscall_regs *r);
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

#endif /* SYSCALLS_H */
