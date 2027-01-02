/*
 * stdio_memory.c - streams that are not files: in memory, or functions of the program.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "stdio_impl.h"

FILE *fopencookie(void *cookie, const char *mode, cookie_io_functions_t io)
{
    int flags = *mode == 'r' ? FREAD : *mode == 'a' ? FWRITE | FAPPEND : FWRITE;
    FILE *stream;

    if (!strchr("rwa", *mode) || !*mode) {
        errno = EINVAL;
        return NULL;
    }
    stream = __stdio_new(-1, strchr(mode, '+') ? flags | FREAD | FWRITE : flags);
    if (stream) {
        stream->io = io;
        stream->cookie = cookie;
    }
    return stream;
}

/* What both kinds of memory have in common. */
struct memory {
    char *data;
    size_t length, room;
    off_t at;
    bool owned, append;
    char **result;              /* of open_memstream() */
    size_t *result_length;
};

static int seek(void *cookie, off_t *offset, int whence)
{
    struct memory *m = cookie;
    off_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? m->at : (off_t)m->length;

    if (base + *offset < 0 || (!m->result && base + *offset > (off_t)m->room)) {
        errno = EINVAL;
        return -1;
    }
    m->at = *offset = base + *offset;
    return 0;
}

/* -------------------------------------------------------------- fmemopen() --- */

static ssize_t fixed_read(void *cookie, char *to, size_t size)
{
    struct memory *m = cookie;
    size_t n = m->at < (off_t)m->length ? m->length - (size_t)m->at : 0;

    n = n < size ? n : size;
    memcpy(to, m->data + m->at, n);
    m->at += (off_t)n;
    return (ssize_t)n;
}

static ssize_t fixed_write(void *cookie, const char *from, size_t size)
{
    struct memory *m = cookie;
    size_t n;

    if (m->append)
        m->at = (off_t)m->length;
    n = m->room - (size_t)m->at;
    n = n < size ? n : size;
    if (!n) {
        errno = ENOSPC;
        return -1;
    }
    memcpy(m->data + m->at, from, n);
    m->at += (off_t)n;
    if (m->at > (off_t)m->length) {
        m->length = (size_t)m->at;
        if (m->length < m->room)
            m->data[m->length] = '\0';
    }
    return (ssize_t)n;
}

static int fixed_close(void *cookie)
{
    struct memory *m = cookie;

    if (m->owned)
        free(m->data);
    free(m);
    return 0;
}

FILE *fmemopen(void *data, size_t size, const char *mode)
{
    static const cookie_io_functions_t io = { fixed_read, fixed_write, seek, fixed_close };
    struct memory *m = calloc(1, sizeof(*m));
    FILE *stream;

    if (!m)
        return NULL;
    m->data = data ? data : calloc(1, size ? size : 1);
    m->owned = !data;
    m->room = size;
    m->append = *mode == 'a';
    if (*mode == 'w' && size)
        m->data[0] = '\0';
    m->length = *mode == 'r' ? size : *mode == 'a' ? strnlen(m->data, size) : 0;
    m->at = m->append ? (off_t)m->length : 0;
    stream = m->data ? fopencookie(m, mode, io) : NULL;
    if (!stream)
        fixed_close(m);
    return stream;
}

/* ---------------------------------------------------------- open_memstream() --- */

static ssize_t growing_write(void *cookie, const char *from, size_t size)
{
    struct memory *m = cookie;
    size_t end = (size_t)m->at + size;

    if (end + 1 > m->room) {
        size_t room = 2 * (end + 1);
        char *data = realloc(m->data, room);

        if (!data)
            return -1;
        memset(data + m->length, 0, room - m->length);
        m->data = data;
        m->room = room;
    }
    memcpy(m->data + m->at, from, size);
    m->at = (off_t)end;
    m->length = end > m->length ? end : m->length;
    m->data[m->length] = '\0';
    *m->result = m->data;
    *m->result_length = m->length;
    return (ssize_t)size;
}

static int growing_close(void *cookie)
{
    free(cookie);               /* the text is the caller's */
    return 0;
}

FILE *open_memstream(char **text, size_t *length)
{
    static const cookie_io_functions_t io = { NULL, growing_write, seek, growing_close };
    struct memory *m = calloc(1, sizeof(*m));
    FILE *stream;

    if (!m)
        return NULL;
    m->data = calloc(1, 64);
    m->room = 64;
    m->result = text;
    m->result_length = length;
    stream = m->data ? fopencookie(m, "w", io) : NULL;
    if (!stream) {
        free(m->data);
        free(m);
        return NULL;
    }
    *text = m->data;
    *length = 0;
    return stream;
}
