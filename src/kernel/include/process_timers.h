/*
 * process_timers.h - the timers of a process that send it signals.
 */
#ifndef PROCESS_TIMERS_H
#define PROCESS_TIMERS_H

#include <spinlock.h>
#include <timer.h>
#include <uapi/signal.h>

struct sig_process;
struct process_timer;

/* The most timers a process can have with timer_create(2). */
#define PROCESS_TIMERS_MAX 32

/* Part of struct sig_process. */
struct process_timers {
    struct timer alarm;                 /* setitimer(ITIMER_REAL), alarm */
    spinlock_t lock;                    /* guards the array */
    struct process_timer *created[PROCESS_TIMERS_MAX];
};

void process_timers_init(struct process_timers *timers);

/* execve deletes the timers of timer_create(2), and keeps the alarm. The end of the
 * process stops everything. Neither may be called with task_all_lock held. */
void process_timers_exec(struct process_timers *timers);
void process_timers_exit(struct process_timers *timers);

/* A signal with si_code SI_TIMER has been taken: fill in its overrun count. */
void process_timers_delivered(struct process_timers *timers,
                              struct siginfo_t *info);

#endif /* PROCESS_TIMERS_H */
