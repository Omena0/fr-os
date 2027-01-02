/*
 * sigqueue.h - a set of pending signals and what is known about each.
 *
 * A thread has one for signals sent to it alone, and the threads of a process
 * share one for signals sent to the process.
 */
#ifndef SIGQUEUE_H
#define SIGQUEUE_H

#include <types.h>
#include <spinlock.h>
#include <uapi/signal.h>

#define SIG_BIT(sig) (1ULL << ((sig) - 1))

/* Real-time signals a queue holds. Sending one more fails with -EAGAIN. */
#define SIGQUEUE_RT_MAX 32

struct sig_queue {
    spinlock_t lock;
    u64 pending;                            /* read without the lock */
    struct siginfo_t info[SIGRTMIN];        /* of a pending standard signal */
    struct siginfo_t rt[SIGQUEUE_RT_MAX];   /* oldest first */
    u32 rt_count;
};

static inline u64 sigqueue_pending(const struct sig_queue *q)
{
    return __atomic_load_n(&q->pending, __ATOMIC_ACQUIRE);
}

void sigqueue_init(struct sig_queue *q);

/*
 * Make info->si_signo pending. A standard signal that is already pending stays as
 * it is; a real-time signal is queued once for every send. Returns 0, or -EAGAIN
 * when the real-time queue is full, or without `may_queue`. kill(2) has no such error, so its signal
 * (SI_USER) is then still delivered, but without its sender.
 */
int sigqueue_add(struct sig_queue *q, const struct siginfo_t *info, bool may_queue);

/* Take one `sig` out of the queue. Returns false if there is none. */
bool sigqueue_take(struct sig_queue *q, int sig, struct siginfo_t *info);

/* Drop every signal in `mask`. */
void sigqueue_discard(struct sig_queue *q, u64 mask);

#endif /* SIGQUEUE_H */
