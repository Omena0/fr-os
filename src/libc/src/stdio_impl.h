/* stdio_impl.h - what is behind a FILE. */
#ifndef STDIO_IMPL_H
#define STDIO_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include "thread_impl.h"

/* Line by line on a terminal, and else in blocks: decided when it is used first. */
#define STDIO_UNDECIDED (-1)

/*
 * The buffer holds either what was read ahead or what is to be written, and never both:
 * __stdio_start_writing() and __stdio_fill() change from one to the other.
 */
struct _IO_FILE {
    struct lock lock;           /* each function takes it */
    int fd;                     /* or -1, and then `io` and `cookie` stand for it */
    int flags;                  /* FREAD | FWRITE | FAPPEND */
    int mode;                   /* _IOFBF, _IOLBF, _IONBF or STDIO_UNDECIDED */
    int ungot;                  /* the byte of ungetc(), or -1 */
    int err;
    int eof;
    unsigned char *buf;
    size_t bufsize;
    size_t rpos;                /* next byte to hand out to the caller */
    size_t rend;                /* bytes in buf that were read */
    size_t wpos;                /* bytes in buf that have to be written */
    unsigned char single;       /* the buffer for reading without one */
    pid_t child;                /* of popen(), or 0 */
    cookie_io_functions_t io;
    void *cookie;
    FILE *next, *previous;      /* all but the standard ones */
};

/* For fflush(NULL), and with it exit(). Who has the lock of the list may take that of a stream,
 * and not the other way around. */
extern FILE *__stdio_open_files;
extern struct lock __stdio_list_lock;

/* A new stream with a buffer, in the list. NULL if there is no memory. */
FILE *__stdio_new(int fd, int flags);

/* Have a byte to read in the buffer. Returns -1 at the end, and if it fails. */
int __stdio_fill(FILE *stream);

/* Give back what was read ahead, and check that it can be written. */
bool __stdio_start_writing(FILE *stream);

off_t __stdio_seek(FILE *stream, off_t offset, int whence);

#endif /* STDIO_IMPL_H */
