/*
 * document.c - a file or a pipe as lines. See document.h.
 */
#include "document.h"
#include "terminal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHUNK 65536

void *resize(void *old, size_t size)
{
    void *memory = realloc(old, size ? size : 1);

    if (!memory) {
        terminal_leave();
        fputs("less: there is not enough memory\n", stderr);
        exit(1);
    }
    return memory;
}

void *allocate(size_t size)
{
    return memset(resize(NULL, size), 0, size);
}

static void add_start(struct document *d, size_t start)
{
    if (d->count == d->starts_room) {
        d->starts_room = d->starts_room ? d->starts_room * 2 : 1024;
        d->starts = resize(d->starts, (size_t)d->starts_room * sizeof(*d->starts));
    }
    d->starts[d->count++] = start;
}

/* `count` more bytes are behind the text. */
static void add_text(struct document *d, size_t count)
{
    const char *at = d->text + d->length, *end = at + count;

    if (count && (!d->length || at[-1] == '\n'))
        add_start(d, d->length);
    while ((at = memchr(at, '\n', (size_t)(end - at))) != NULL && ++at < end)
        add_start(d, (size_t)(at - d->text));
    d->length += count;
}

struct document *document_open(const char *name)
{
    bool is_input = !strcmp(name, "-");
    int fd = is_input ? STDIN_FILENO : open(name, O_RDONLY | O_CLOEXEC);
    struct document *d;
    struct stat st = { 0 };

    if (fd < 0)
        return NULL;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (!is_input)
            close(fd);
        errno = EISDIR;
        return NULL;
    }
    d = allocate(sizeof(*d));
    d->name = is_input ? "standard input" : name;
    d->fd = fd;
    d->regular = S_ISREG(st.st_mode);
    return d;
}

struct document *document_of_text(const char *name, const char *text)
{
    struct document *d = allocate(sizeof(*d));
    size_t length = strlen(text);

    d->name = name;
    d->fd = -1;
    d->ended = true;
    d->text = memcpy(allocate(length + 1), text, length);
    add_text(d, length);
    return d;
}

bool document_read(struct document *d)
{
    ssize_t n;

    if (d->fd < 0)
        return false;
    if (d->room - d->length < CHUNK) {
        d->room = d->room ? d->room * 2 : 2 * CHUNK;
        d->text = resize(d->text, d->room);
    }
    n = read(d->fd, d->text + d->length, CHUNK);
    if (n < 0 && errno == EINTR)
        return false;
    /* What cannot be read has ended too, and a file where it gives less than it was asked for. */
    d->ended = n <= 0 || (d->regular && n < CHUNK);
    if (n > 0)
        add_text(d, (size_t)n);
    return n > 0;
}

bool document_has(struct document *d, long line)
{
    while (!d->ended && d->count <= line + 1 &&
           !(d->count == line + 1 && d->text[d->length - 1] == '\n'))
        if (!document_read(d))
            break;
    return line < d->count;
}

void document_read_all(struct document *d)
{
    while (!d->ended && document_read(d))
        ;
}

const char *document_line(const struct document *d, long line, size_t *length)
{
    size_t start = d->starts[line], end = line + 1 < d->count ? d->starts[line + 1] : d->length;

    *length = end - start - (end > start && d->text[end - 1] == '\n');
    return d->text + start;
}
