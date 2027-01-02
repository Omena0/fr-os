/*
 * load.c - the load of the system: how many threads want to run, on average. See load.h.
 */
#include <load.h>
#include <sched.h>

#define INTERVAL_TICKS (5 * SCHED_HZ)
#define ONE (1u << LOAD_SHIFT)

/* What is left after 5 seconds of a load from before, in averages over 1, 5 and 15 minutes:
 * exp(-5/60), exp(-5/300) and exp(-5/900). */
static const u32 kept[LOAD_AVERAGES] = { 60296, 64453, 65173 };

static u32 averages[LOAD_AVERAGES];

static u32 running_now(void)
{
    u64 count = 0;

    for (u32 cpu = 0; cpu < MAX_CPUS; cpu++) {
        const struct runqueue *rq = sched_runqueues[cpu];

        /* The queue is without the task that has the processor. */
        if (rq)
            count += rq->nr_running + (rq->current && rq->current != rq->idle);
    }
    return (u32)count;
}

void load_tick(u64 now)
{
    u32 running;

    if (now % INTERVAL_TICKS)
        return;
    running = running_now();
    for (int i = 0; i < LOAD_AVERAGES; i++)
        averages[i] = (u32)(((u64)averages[i] * kept[i] +
                             (u64)running * ONE * (ONE - kept[i])) >> LOAD_SHIFT);
}

u32 load_average(unsigned int which)
{
    return __atomic_load_n(&averages[which], __ATOMIC_RELAXED);
}
