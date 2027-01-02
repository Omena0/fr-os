/*
 * usage.h - the CPU time and other things that threads and processes have used.
 *
 * The time is taken on each way into the kernel and back, and so is exact, also for what was
 * in the program and what in the kernel. The thread keeps it, and hands it to its process on
 * each tick and when it loses the CPU, so what a thread has used still counts when it is gone.
 * It is in the units of ktime_cycles(), because system calls should not have to divide.
 */
#ifndef USAGE_H
#define USAGE_H

#include <types.h>

struct address_space;
struct sig_process;
struct task;

struct usage {
    u64 user, system;           /* CPU time */
    u64 faults;                 /* page faults that were resolved */
    u64 voluntary;              /* times it gave up the CPU to wait */
    u64 involuntary;            /* times it had to let others run */
    u64 memory_peak;            /* the most pages that it had at a time */
};

/* In struct task. */
struct usage_thread {
    struct usage total;
    u64 new_user, new_system;   /* not in `total` yet, and not in that of the process */
    u64 since;                  /* when the time was taken last */
};

/* The current task comes from user mode, or goes back there. Interrupts are off. */
void usage_enter_kernel(struct task *t);
void usage_leave_kernel(struct task *t);

/* A switch from `prev`, which goes on waiting if it `waits`, to `next`. */
void usage_switch(struct task *prev, struct task *next, bool waits);

/* Hand over what the current task has used until now. Interrupts are off. */
void usage_hand_over(struct task *t);
void usage_fault(struct task *t);

/* Remember the peak of `mm`, before the process of `t` stops using it. NULL is allowed. */
void usage_note_memory(struct task *t, const struct address_space *mm);

/* What a process or a thread has used so far, and the children that a process waited for. */
struct usage usage_of_process(const struct sig_process *p);
struct usage usage_of_thread(const struct task *t);
struct usage usage_of_children(const struct sig_process *p);

/* A child was waited for: what it and its own children used is now of `parent`. */
void usage_add_child(struct sig_process *parent, const struct sig_process *child);

/* The body of getrusage(2), also for wait4(2), which has the numbers already. */
long sys_getrusage(s64 who, u64 user_rusage);
long usage_copy_to_user(u64 user_rusage, const struct usage *usage);

#endif /* USAGE_H */
