/*
 * stdio_line.c - reading lines of any length.
 */
#include "stdio_impl.h"
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

ssize_t getdelim(char **line, size_t *size, int delimiter, FILE *stream)
{
    WITH_LOCK(&stream->lock);
    size_t used = 0;
    bool done = false;

    if (!line || !size) {
        errno = EINVAL;
        return -1;
    }
    while (!done) {
        unsigned char pushed = (unsigned char)stream->ungot;
        const unsigned char *from, *end;
        size_t n;

        if (stream->ungot >= 0) {
            stream->ungot = -1;
            from = &pushed;
            n = 1;
        } else if (__stdio_fill(stream)) {
            break;
        } else {
            from = stream->buf + stream->rpos;
            n = stream->rend - stream->rpos;
        }
        end = memchr(from, delimiter, n);
        if (end) {
            n = (size_t)(end - from) + 1;
            done = true;
        }
        if (!*line || used + n + 1 > *size) {
            size_t room = used + n + 1 > 128 ? 2 * (used + n + 1) : 128;
            char *more = realloc(*line, room);

            if (!more)
                return -1;
            *line = more;
            *size = room;
        }
        memcpy(*line + used, from, n);
        used += n;
        if (from != &pushed)
            stream->rpos += n;
    }
    if (!used || stream->err)
        return -1;
    (*line)[used] = '\0';
    return (ssize_t)used;
}

ssize_t getline(char **line, size_t *size, FILE *stream)
{
    return getdelim(line, size, '\n', stream);
}
