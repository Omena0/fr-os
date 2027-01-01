/* stdio_impl.h - what is behind a FILE. */
#ifndef STDIO_IMPL_H
#define STDIO_IMPL_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

struct _IO_FILE {
    int fd;
    int flags;                  /* FREAD | FWRITE | FAPPEND */
    int mode;                   /* _IOFBF, _IOLBF or _IONBF */
    int ungot;                  /* the byte of ungetc(), or -1 */
    int err;
    int eof;
    unsigned char *buf;
    size_t bufsize;
    size_t rpos;                /* next byte to hand out to the caller */
    size_t rend;                /* bytes in buf that were read */
    size_t wpos;                /* bytes in buf that have to be written */
    pid_t child;                /* of popen(), or 0 */
    FILE *next, *previous;      /* all but the standard ones */
};

/* For fflush(NULL), and with it exit(). */
extern FILE *__stdio_open_files;

/* Have a byte to read in the buffer. Returns -1 at the end, and if it fails. */
int __stdio_fill(FILE *stream);

#endif /* STDIO_IMPL_H */
