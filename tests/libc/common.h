/*
 * common.h - for the programs that compare Fr Libc with the C library of this machine.
 *
 * tests/libc_cases.py builds both into one program, where all names of Fr Libc start with fr_.
 */
#ifndef LIBC_COMMON_H
#define LIBC_COMMON_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Declares fr_name, which has the type of name. */
#define FR(name) extern __typeof__(name) fr_##name

extern __thread int fr___errno;

/* There is only one thread, and so nothing that needs the locks of Fr Libc (lock.c). */
bool __threads_exist;
void __lock_take(void *lock);
void __lock_drop(void *lock);
bool __lock_try(void *lock);
void __lock_take(void *lock) { (void)lock; abort(); }
void __lock_drop(void *lock) { (void)lock; abort(); }
bool __lock_try(void *lock)  { (void)lock; abort(); }

#define COUNT(array) (sizeof(array) / sizeof(*(array)))
#define PICK(array)  ((array)[random_below(COUNT(array))])

static uint64_t random_state = 88172645463325252u;
static long checks, failures;

static inline uint64_t random_bits(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return random_state;
}

static inline uint64_t random_below(uint64_t n)
{
    return random_bits() % n;
}

/* Counts a check, and prints what is wrong, the first times. */
#define CHECK(ok, ...)                          \
    do {                                        \
        checks++;                               \
        if (!(ok) && failures++ < 15) {         \
            printf("  ");                       \
            printf(__VA_ARGS__);                \
            putchar('\n');                      \
        }                                       \
    } while (0)

/* The arguments are the seed and how many rounds. */
static inline long start(int argc, char **argv)
{
    if (argc != 3)
        exit(2);
    random_state ^= strtoull(argv[1], NULL, 0) * 7919;
    return atol(argv[2]);
}

static inline int finish(void)
{
    printf("%ld checks, %ld wrong\n", checks, failures);
    return failures != 0;
}

#endif /* LIBC_COMMON_H */
