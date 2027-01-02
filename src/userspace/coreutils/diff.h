/* diff.h - what the two parts of diff share: two files as lines, and how they are different. */
#ifndef COREUTIL_DIFF_H
#define COREUTIL_DIFF_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

struct line {
    const char *text;
    size_t length;              /* without the newline */
};

struct file {
    const char *name;
    const char *label;          /* what to print instead of the name and the time, or NULL */
    char *text;
    size_t length;
    struct timespec time;
    struct line *lines;
    long count;
    bool unfinished;            /* the last line has no newline */
};

/* Lines in a row that are only in one file, or that are different. */
struct change {
    long start[2], count[2];
    bool ignored;
};

enum format { FORMAT_NORMAL, FORMAT_UNIFIED, FORMAT_CONTEXT };

struct output {
    int format;                 /* enum format */
    long context;               /* how many lines around each change */
    bool functions;             /* say in which function of a C program it is */
    bool colors;
};

void diff_print(const struct output *output, const struct file files[2],
                const struct change *changes, long count);

#endif
