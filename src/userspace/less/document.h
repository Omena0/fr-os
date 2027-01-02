/* document.h - a file or a pipe as lines. It is read only as far as somebody looks. */
#ifndef LESS_DOCUMENT_H
#define LESS_DOCUMENT_H

#include <stdbool.h>
#include <stddef.h>

struct document {
    const char *name;
    int fd;                     /* -1 for a text that was there from the start */
    bool regular;               /* a file, and no pipe or terminal */
    bool ended;                 /* all of it was read, as far as we know */
    char *text;
    size_t length, room;
    size_t *starts;             /* where each line starts */
    long count, starts_room;    /* the lines that began. The last one may not be complete */
};

/* These end the program if there is no memory. */
void *allocate(size_t size);
void *resize(void *old, size_t size);

/* NULL, with errno, if it cannot be read. "-" is standard input. */
struct document *document_open(const char *name);
struct document *document_of_text(const char *name, const char *text);

/* Read some more, and wait for it if need be. Returns false at the end, and if a signal came. */
bool document_read(struct document *d);
/* Whether there is such a line. Reads until all of it is there. */
bool document_has(struct document *d, long line);
/* Read everything. */
void document_read_all(struct document *d);
/* A line without its newline. */
const char *document_line(const struct document *d, long line, size_t *length);

#endif
