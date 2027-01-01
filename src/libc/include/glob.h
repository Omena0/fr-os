/* glob.h - the files that a pattern stands for. */
#ifndef GLOB_H
#define GLOB_H

#include <stddef.h>

typedef struct {
    size_t gl_pathc;
    char **gl_pathv;            /* with a NULL at the end */
    size_t gl_offs;             /* free places ahead of them, with GLOB_DOOFFS */
} glob_t;

#define GLOB_ERR        0x01    /* stop at a directory that cannot be read */
#define GLOB_MARK       0x02    /* a slash after directories */
#define GLOB_NOSORT     0x04
#define GLOB_DOOFFS     0x08
#define GLOB_NOCHECK    0x10    /* the pattern itself, if nothing matches */
#define GLOB_APPEND     0x20
#define GLOB_NOESCAPE   0x40

#define GLOB_NOSPACE    1
#define GLOB_ABORTED    2
#define GLOB_NOMATCH    3

int glob(const char *pattern, int flags, int (*error)(const char *path, int number),
         glob_t *result);
void globfree(glob_t *result);

#endif /* GLOB_H */
