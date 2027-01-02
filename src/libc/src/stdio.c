/*
 * stdio.c - buffered streams: reading, writing, and the printf() family for them.
 *
 * Opening them is in stdio_open.c, those in memory in stdio_memory.c.
 */
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "stdio_impl.h"

extern size_t __libc_vformat(void (*sink)(void *ctx, const char *data, size_t n), void *ctx,
                             const char *fmt, va_list ap);

/* The standard streams exist before malloc() can be used. */
static unsigned char buffers[3][BUFSIZ];

#define STANDARD(number, access, how)                                            \
    {                                                                            \
        .fd = number, .flags = access, .mode = how, .ungot = -1,                 \
        .buf = buffers[number], .bufsize = BUFSIZ,                               \
    }
static struct _IO_FILE stdin_file = STANDARD(STDIN_FILENO, FREAD, _IOFBF);
static struct _IO_FILE stdout_file = STANDARD(STDOUT_FILENO, FWRITE, STDIO_UNDECIDED);
static struct _IO_FILE stderr_file = STANDARD(STDERR_FILENO, FWRITE, _IONBF);

FILE *stdin = &stdin_file;
FILE *stdout = &stdout_file;
FILE *stderr = &stderr_file;

/* ---------------------------------------------------------- below the buffer --- */

/* All of it, as a pipe can take less than it was offered. */
static int write_all(FILE *stream, const unsigned char *data, size_t n)
{
    while (n) {
        ssize_t done = stream->fd >= 0 ? write(stream->fd, data, n)
                     : stream->io.write
                         ? stream->io.write(stream->cookie, (const char *)data, n)
                         : (ssize_t)n;

        if (done < 0 && errno == EINTR)
            continue;
        if (done <= 0) {
            stream->err = 1;
            return -1;
        }
        data += done;
        n -= (size_t)done;
    }
    return 0;
}

/* Returns how much it was, and 0 at the end and if it fails. */
static size_t read_some(FILE *stream, void *to, size_t size)
{
    ssize_t n;

    do
        n = stream->fd >= 0 ? read(stream->fd, to, size)
          : stream->io.read ? stream->io.read(stream->cookie, to, size) : 0;
    while (n < 0 && errno == EINTR);
    if (n < 0)
        stream->err = 1;
    else if (!n)
        stream->eof = 1;
    return n > 0 ? (size_t)n : 0;
}

off_t __stdio_seek(FILE *stream, off_t offset, int whence)
{
    if (stream->fd >= 0)
        return lseek(stream->fd, offset, whence);
    if (!stream->io.seek) {
        errno = ESPIPE;
        return -1;
    }
    return stream->io.seek(stream->cookie, &offset, whence) < 0 ? -1 : offset;
}

/* ------------------------------------------------------------------ output --- */

int fflush(FILE *stream)
{
    size_t n;

    if (!stream) {
        int rc = fflush(stdout) | fflush(stderr);
        WITH_LOCK(&__stdio_list_lock);

        for (FILE *f = __stdio_open_files; f; f = f->next)
            /* One that somebody reads from may be locked for long. */
            if (__atomic_load_n(&f->wpos, __ATOMIC_RELAXED))
                rc |= fflush(f);
        return rc;
    }
    WITH_LOCK(&stream->lock);

    /* What cannot be written is dropped, or each later call would fail because of it. */
    n = stream->wpos;
    stream->wpos = 0;
    return n && write_all(stream, stream->buf, n) < 0 ? EOF : 0;
}

bool __stdio_start_writing(FILE *stream)
{
    if (!(stream->flags & FWRITE)) {
        errno = EBADF;
        stream->err = 1;
        return false;
    }
    if (stream->mode == STDIO_UNDECIDED) {
        int saved = errno;

        stream->mode = isatty(stream->fd) ? _IOLBF : _IOFBF;
        errno = saved;
    }
    if (stream->rpos < stream->rend || stream->ungot >= 0)
        return fseeko(stream, 0, SEEK_CUR) == 0;
    return true;
}

/* Returns false if it could not be written. */
static bool put(FILE *stream, const void *data, size_t n)
{
    const unsigned char *from = data;

    if (!n)
        return true;
    if (!__stdio_start_writing(stream))
        return false;
    if (stream->mode == _IONBF)
        return write_all(stream, from, n) == 0;
    while (n) {
        size_t part = stream->bufsize - stream->wpos;

        /* What fills the buffer more than once does not need it. */
        if (!stream->wpos && n >= stream->bufsize && stream->mode == _IOFBF)
            return write_all(stream, from, n) == 0;
        part = part < n ? part : n;
        memcpy(stream->buf + stream->wpos, from, part);
        stream->wpos += part;
        if ((stream->wpos == stream->bufsize ||
             (stream->mode == _IOLBF && memchr(from, '\n', part))) && fflush(stream))
            return false;
        from += part;
        n -= part;
    }
    return true;
}

size_t fwrite(const void *data, size_t size, size_t count, FILE *stream)
{
    WITH_LOCK(&stream->lock);
    size_t total;

    if (__builtin_mul_overflow(size, count, &total)) {
        errno = EOVERFLOW;
        return 0;
    }
    return total && put(stream, data, total) ? count : 0;
}

int fputc(int c, FILE *stream)
{
    WITH_LOCK(&stream->lock);
    unsigned char byte = (unsigned char)c;

    /* Nearly all of them only go to the buffer. */
    if (stream->mode == _IOFBF && stream->wpos && stream->wpos + 1 < stream->bufsize) {
        stream->buf[stream->wpos++] = byte;
        return byte;
    }
    return put(stream, &byte, 1) ? byte : EOF;
}

int putc(int c, FILE *stream)
{
    return fputc(c, stream);
}

int putchar(int c)
{
    return fputc(c, stdout);
}

int fputs(const char *s, FILE *stream)
{
    WITH_LOCK(&stream->lock);

    return put(stream, s, strlen(s)) ? 0 : EOF;
}

int puts(const char *s)
{
    WITH_LOCK(&stdout->lock);

    return fputs(s, stdout) == EOF || putchar('\n') == EOF ? EOF : 0;
}

/* ------------------------------------------------------------------- input --- */

int __stdio_fill(FILE *stream)
{
    if (stream->rpos < stream->rend)
        return 0;
    if (!(stream->flags & FREAD)) {
        errno = EBADF;
        stream->err = 1;
        return -1;
    }
    if (stream->wpos && fflush(stream))
        return -1;
    /* Somebody who is to answer has to see the question. */
    if (stream == stdin && stdout->mode == _IOLBF)
        fflush(stdout);
    if (!stream->bufsize || stream->mode == _IONBF) {
        stream->buf = &stream->single;
        stream->bufsize = 1;
    }
    stream->rpos = 0;
    stream->rend = read_some(stream, stream->buf, stream->bufsize);
    return stream->rend ? 0 : -1;
}

int fgetc(FILE *stream)
{
    WITH_LOCK(&stream->lock);

    if (stream->ungot >= 0) {
        int c = stream->ungot;

        stream->ungot = -1;
        return c;
    }
    return __stdio_fill(stream) ? EOF : stream->buf[stream->rpos++];
}

int getc(FILE *stream)
{
    return fgetc(stream);
}

int getchar(void)
{
    return fgetc(stdin);
}

/* One byte, which is all that POSIX promises. */
int ungetc(int c, FILE *stream)
{
    WITH_LOCK(&stream->lock);

    if (c == EOF || stream->ungot >= 0)
        return EOF;
    stream->ungot = (unsigned char)c;
    stream->eof = 0;
    return (unsigned char)c;
}

size_t fread(void *data, size_t size, size_t count, FILE *stream)
{
    WITH_LOCK(&stream->lock);
    unsigned char *to = data;
    size_t total, got = 0;

    if (__builtin_mul_overflow(size, count, &total)) {
        errno = EOVERFLOW;
        return 0;
    }
    if (!total)
        return 0;
    if (stream->ungot >= 0)
        to[got++] = (unsigned char)fgetc(stream);
    while (got < total) {
        size_t n = stream->rend - stream->rpos;

        if (!n && total - got >= stream->bufsize && (stream->flags & FREAD) && !stream->wpos) {
            n = read_some(stream, to + got, total - got);
            if (!n)
                break;
            got += n;
            continue;
        }
        if (!n && __stdio_fill(stream))
            break;
        n = stream->rend - stream->rpos;
        n = n < total - got ? n : total - got;
        memcpy(to + got, stream->buf + stream->rpos, n);
        stream->rpos += n;
        got += n;
    }
    return got / size;
}

char *fgets(char *s, int size, FILE *stream)
{
    WITH_LOCK(&stream->lock);
    int n = 0, c = 0;

    while (n < size - 1 && c != '\n' && (c = fgetc(stream)) != EOF)
        s[n++] = (char)c;
    if (size <= 0 || (!n && size > 1))
        return NULL;
    s[n] = '\0';
    return s;
}

/* ------------------------------------------------------------------- state --- */

int ferror(FILE *stream)
{
    return stream->err;
}

int feof(FILE *stream)
{
    return stream->eof;
}

void clearerr(FILE *stream)
{
    WITH_LOCK(&stream->lock);

    stream->err = stream->eof = 0;
}

/* Only before the stream was used, as POSIX says. A buffer of the caller stays theirs. */
int setvbuf(FILE *stream, char *buf, int mode, size_t size)
{
    WITH_LOCK(&stream->lock);

    if ((mode != _IOFBF && mode != _IOLBF && mode != _IONBF) || stream->wpos ||
        stream->rpos < stream->rend) {
        errno = EINVAL;
        return -1;
    }
    if (mode != _IONBF && buf && size) {
        stream->buf = (unsigned char *)buf;
        stream->bufsize = size;
    }
    stream->mode = mode;
    return 0;
}

void setbuf(FILE *stream, char *buf)
{
    setvbuf(stream, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}

void setlinebuf(FILE *stream)
{
    setvbuf(stream, NULL, _IOLBF, 0);
}

/* ------------------------------------------------------------------ printf --- */

static void to_stream(void *stream, const char *data, size_t n)
{
    put(stream, data, n);
}

int vfprintf(FILE *stream, const char *format, va_list ap)
{
    WITH_LOCK(&stream->lock);
    unsigned char buf[512];
    int error = stream->err;
    bool unbuffered = stream->mode == _IONBF && __stdio_start_writing(stream);
    size_t n, size = stream->bufsize;
    unsigned char *own = stream->buf;

    /* Each message should still be one piece. */
    if (unbuffered) {
        stream->mode = _IOFBF;
        stream->buf = buf;
        stream->bufsize = sizeof(buf);
    }
    stream->err = 0;
    n = __libc_vformat(to_stream, stream, format, ap);
    if (unbuffered) {
        fflush(stream);
        stream->mode = _IONBF;
        stream->buf = own;
        stream->bufsize = size;
    }
    if (stream->err || n > INT_MAX)
        return -1;
    stream->err = error;
    return (int)n;
}

int fprintf(FILE *stream, const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vfprintf(stream, format, ap);
    va_end(ap);
    return n;
}

int vprintf(const char *format, va_list ap)
{
    return vfprintf(stdout, format, ap);
}

int printf(const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vfprintf(stdout, format, ap);
    va_end(ap);
    return n;
}

int vdprintf(int fd, const char *format, va_list ap)
{
    struct _IO_FILE stream = { .fd = fd, .flags = FWRITE, .mode = _IONBF, .ungot = -1 };

    return vfprintf(&stream, format, ap);
}

int dprintf(int fd, const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vdprintf(fd, format, ap);
    va_end(ap);
    return n;
}

void perror(const char *s)
{
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else
        fprintf(stderr, "%s\n", strerror(errno));
}

/* --------------------------------------------------------------- threads --- */

int ftrylockfile(FILE *stream)
{
    return __lock_try(&stream->lock) ? 0 : EBUSY;
}

void flockfile(FILE *stream)
{
    __lock_take(&stream->lock);
}

void funlockfile(FILE *stream)
{
    __lock_drop(&stream->lock);
}
