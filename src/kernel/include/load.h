/*
 * load.h - the load of the system: how many threads want to run, averaged over the last 1, 5
 * and 15 minutes. Newer seconds count more than older ones.
 */
#ifndef LOAD_H
#define LOAD_H

#include <types.h>

#define LOAD_AVERAGES 3
#define LOAD_SHIFT    16        /* the numbers have so many bits behind the point */

/* On each tick of the first processor. */
void load_tick(u64 now);

u32 load_average(unsigned int which);

#endif /* LOAD_H */
