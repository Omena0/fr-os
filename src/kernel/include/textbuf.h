/*
 * textbuf.h - text that is written piece by piece and grows as needed.
 */
#ifndef TEXTBUF_H
#define TEXTBUF_H

#include <types.h>

/* Starts as { 0 }. If there is no memory, what follows is lost and `failed` is set. */
struct textbuf {
    char *data;             /* not terminated by a NUL */
    size_t len, size;
    bool failed;
};

void text_printf(struct textbuf *t, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void text_append(struct textbuf *t, const void *data, size_t len);
/* Room for `len` more bytes at the end, which the caller fills and then adds to t->len.
 * NULL if there is no memory. */
char *text_reserve(struct textbuf *t, size_t len);
void text_free(struct textbuf *t);

#endif /* TEXTBUF_H */
