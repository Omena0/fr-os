/*
 * process_timers.h - the timers of a process that send it signals.
 */
#ifndef PROCESS_TIMERS_H
#define PROCESS_TIMERS_H

#include <spinlock.h>
#include <timer.h>
#include <uapi/signal.h>

struct process_timer;
struct sig_process;
struct task;

/* The most timers a process can have with timer_create(2). */
#define PROCESS_TIMERS_MAX 32

/* A timer that runs while the process does. In ns of its CPU time. */
struct cpu_timer {
    u64 next;                           /* or 0 if it does not run */
    u64 interval;
};

/* Part of struct sig_process. */
struct process_timers {
    struct timer alarm;                 /* setitimer(ITIMER_REAL), alarm */
    spinlock_t cpu_lock;                /* guards the next two. The tick takes it. */
    struct cpu_timer virtual;           /* ITIMER_VIRTUAL: in the program */
    struct cpu_timer prof;              /* ITIMER_PROF: also in the kernel */
    spinlock_t lock;                    /* guards the array */
    struct process_timer *created[PROCESS_TIMERS_MAX];
};

void process_timers_init(struct process_timers *timers);

/* execve deletes the timers of timer_create(2), and keeps those of setitimer(2). The end of the
 * process stops everything. Neither may be called with task_all_lock held. */
void process_timers_exec(struct process_timers *timers);
void process_timers_exit(struct process_timers *timers);

/* On each tick, for the running task: the timers of CPU time. */
void process_timers_tick(struct task *t);

/* A signal with si_code SI_TIMER has been taken: fill in its overrun count. */
void process_timers_delivered(struct process_timers *timers,
                              struct siginfo_t *info);

#endif /* PROCESS_TIMERS_H */
