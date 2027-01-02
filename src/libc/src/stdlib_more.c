/*
 * stdlib_more.c - functions of stdlib.h and inttypes.h that are needed less often.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

intmax_t imaxabs(intmax_t n)
{
    return n < 0 ? -n : n;
}

imaxdiv_t imaxdiv(intmax_t numerator, intmax_t denominator)
{
    return (imaxdiv_t){ numerator / denominator, numerator % denominator };
}

intmax_t strtoimax(const char *text, char **end, int base)
{
    return strtoll(text, end, base);
}

uintmax_t strtoumax(const char *text, char **end, int base)
{
    return strtoull(text, end, base);
}

/* --------------------------------------------------------------- sorting --- */

/* qsort() has no argument for it. The one before is put back, so a comparison can sort too. */
static __thread struct {
    int (*compare)(const void *, const void *, void *);
    void *context;
} sorting;

static int compare_with_context(const void *a, const void *b)
{
    return sorting.compare(a, b, sorting.context);
}

void qsort_r(void *base, size_t count, size_t size,
             int (*compare)(const void *, const void *, void *), void *context)
{
    __typeof__(sorting) before = sorting;

    sorting.compare = compare;
    sorting.context = context;
    qsort(base, count, size, compare_with_context);
    sorting = before;
}

/* -------------------------------------------------------- random numbers --- */

int rand_r(unsigned int *seed)
{
    *seed = *seed * 1103515245 + 12345;
    return (int)((*seed ^ *seed >> 16) & RAND_MAX);
}

long random(void)
{
    return rand();
}

void srandom(unsigned int seed)
{
    srand(seed);
}

/* The sequence that POSIX describes, the same everywhere. */
static unsigned short state48[3] = { 0x330e, 0xabcd, 0x1234 };

static uint64_t next48(unsigned short state[3])
{
    uint64_t x = state[0] | (uint64_t)state[1] << 16 | (uint64_t)state[2] << 32;

    x = (x * 0x5deece66d + 11) & 0xffffffffffff;
    for (int i = 0; i < 3; i++)
        state[i] = (unsigned short)(x >> (16 * i));
    return x;
}

double erand48(unsigned short state[3])
{
    return (double)next48(state) / (double)(1ull << 48);
}

double drand48(void)
{
    return erand48(state48);
}

long lrand48(void)
{
    return (long)(next48(state48) >> 17);
}

long mrand48(void)
{
    return (int32_t)(next48(state48) >> 16);
}

void srand48(long seed)
{
    state48[0] = 0x330e;
    state48[1] = (unsigned short)seed;
    state48[2] = (unsigned short)(seed >> 16);
}

/* ------------------------------------------------------------- the system --- */

#define QUICK_MAX 32

static void (*quick_functions[QUICK_MAX])(void);
static int quick_count;

int at_quick_exit(void (*function)(void))
{
    if (quick_count == QUICK_MAX)
        return -1;
    quick_functions[quick_count++] = function;
    return 0;
}

void quick_exit(int status)
{
    while (quick_count)
        quick_functions[--quick_count]();
    _exit(status);
}

char *secure_getenv(const char *name)
{
    return getuid() != geteuid() || getgid() != getegid() ? NULL : getenv(name);
}

int getloadavg(double *load, int count)
{
    FILE *file = fopen("/proc/loadavg", "re");
    int n = 0;

    while (file && n < count && n < 3 && fscanf(file, "%lf", &load[n]) == 1)
        n++;
    if (file)
        fclose(file);
    return n ? n : -1;
}
