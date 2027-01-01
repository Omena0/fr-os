/*
 * random.h - random numbers that nobody can guess.
 */
#ifndef RANDOM_H
#define RANDOM_H

#include <types.h>

/* From anywhere, also interrupt handlers. Never fails. */
void random_bytes(void *buf, size_t size);
u64 random_u64(void);

/* Mix in something that is hard to know from outside, such as when a key was pressed. */
void random_add(u64 value);

#endif /* RANDOM_H */
