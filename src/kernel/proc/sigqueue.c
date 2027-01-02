/*
 * sigqueue.c - pending signals. See sigqueue.h.
 */
#include <kstring.h>
#include <sigqueue.h>
#include <uapi/errno.h>

static bool is_realtime(int sig)
{
    return sig >= SIGRTMIN;
}

void sigqueue_init(struct sig_queue *q)
{
    memset(q, 0, sizeof(*q));
    spinlock_init(&q->lock);
}

int sigqueue_add(struct sig_queue *q, const struct siginfo_t *info, bool may_queue)
{
    int sig = info->si_signo;
    u64 flags = spinlock_irqsave(&q->lock);
    int rc = 0;

    if (!is_realtime(sig)) {
        if (!(q->pending & SIG_BIT(sig)))
            q->info[sig] = *info;
    } else if (may_queue && q->rt_count < SIGQUEUE_RT_MAX) {
        q->rt[q->rt_count++] = *info;
    } else if (info->si_code != SI_USER) {
        rc = -EAGAIN;
    }
    if (rc == 0)
        __atomic_fetch_or(&q->pending, SIG_BIT(sig), __ATOMIC_RELEASE);
    spinlock_unlock_irqrestore(&q->lock, flags);
    return rc;
}

/* Remove rt[i], and keep the others in order. */
static void rt_remove(struct sig_queue *q, u32 i)
{
    q->rt_count--;
    memmove(&q->rt[i], &q->rt[i + 1], (q->rt_count - i) * sizeof(q->rt[0]));
}

bool sigqueue_take(struct sig_queue *q, int sig, struct siginfo_t *info)
{
    u64 flags = spinlock_irqsave(&q->lock);
    bool found = (q->pending & SIG_BIT(sig)) != 0;
    bool more = false;

    if (found && !is_realtime(sig)) {
        *info = q->info[sig];
    } else if (found) {
        bool taken = false;

        /* What is left if the queue was full when the signal was sent. */
        *info = (struct siginfo_t){ .si_signo = sig, .si_code = SI_USER };
        for (u32 i = 0; i < q->rt_count;) {
            if (q->rt[i].si_signo != sig) {
                i++;
            } else if (!taken) {
                *info = q->rt[i];
                rt_remove(q, i);
                taken = true;
            } else {
                more = true;
                break;
            }
        }
    }
    if (found && !more)
        __atomic_fetch_and(&q->pending, ~SIG_BIT(sig), __ATOMIC_RELEASE);
    spinlock_unlock_irqrestore(&q->lock, flags);
    return found;
}

void sigqueue_discard(struct sig_queue *q, u64 mask)
{
    u64 flags = spinlock_irqsave(&q->lock);

    __atomic_fetch_and(&q->pending, ~mask, __ATOMIC_RELEASE);
    for (u32 i = 0; i < q->rt_count;) {
        if (SIG_BIT(q->rt[i].si_signo) & mask)
            rt_remove(q, i);
        else
            i++;
    }
    spinlock_unlock_irqrestore(&q->lock, flags);
}
