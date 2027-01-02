/*
 * stdio_open.c - opening and closing streams, and moving in them.
 */
#include "stdio_impl.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

FILE *__stdio_open_files;
struct lock __stdio_list_lock;

/* "r", "w" or "a", then in any order "b", which means nothing here, "+" for reading and
 * writing, "e" to close it in execve, and "x" to fail if the file exists. */
static bool parse_mode(const char *mode, int *open_flags, int *flags)
{
    switch (*mode) {
    case 'r': *open_flags = O_RDONLY; *flags = FREAD; break;
    case 'w': *open_flags = O_WRONLY | O_CREAT | O_TRUNC; *flags = FWRITE; break;
    case 'a': *open_flags = O_WRONLY | O_CREAT | O_APPEND; *flags = FWRITE | FAPPEND; break;
    default:  goto bad;
    }
    for (mode++; *mode; mode++) {
        switch (*mode) {
        case 'b': break;
        case 'e': *open_flags |= O_CLOEXEC; break;
        case 'x': *open_flags |= O_EXCL; break;
        case '+':
            *open_flags = (*open_flags & ~O_ACCMODE) | O_RDWR;
            *flags |= FREAD | FWRITE;
            break;
        default: goto bad;
        }
    }
    return true;
bad:
    errno = EINVAL;
    return false;
}

static void reset(FILE *stream, int fd, int flags)
{
    stream->fd = fd;
    stream->flags = flags;
    stream->ungot = -1;
    stream->err = stream->eof = 0;
    stream->rpos = stream->rend = stream->wpos = 0;
}

FILE *__stdio_new(int fd, int flags)
{
    FILE *stream = calloc(1, sizeof(*stream) + BUFSIZ);

    if (!stream)
        return NULL;
    reset(stream, fd, flags);
    stream->mode = _IOFBF;
    stream->buf = (unsigned char *)(stream + 1);
    stream->bufsize = BUFSIZ;
    WITH_LOCK(&__stdio_list_lock);

    stream->next = __stdio_open_files;
    if (stream->next)
        stream->next->previous = stream;
    __stdio_open_files = stream;
    return stream;
}

static bool is_standard(const FILE *stream)
{
    return stream == stdin || stream == stdout || stream == stderr;
}

FILE *fdopen(int fd, const char *mode)
{
    int open_flags, flags, now;

    if (!parse_mode(mode, &open_flags, &flags) || (now = fcntl(fd, F_GETFL)) < 0)
        return NULL;
    if ((now & O_ACCMODE) != O_RDWR && (now & O_ACCMODE) != (open_flags & O_ACCMODE)) {
        errno = EINVAL;
        return NULL;
    }
    if ((open_flags & O_APPEND) && !(now & O_APPEND))
        fcntl(fd, F_SETFL, now | O_APPEND);
    if (open_flags & O_CLOEXEC)
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    return __stdio_new(fd, flags);
}

/* "a" starts at the end, so that ftell() says where the output goes. */
static int open_stream(const char *path, int open_flags, int flags)
{
    int fd = open(path, open_flags, 0666);

    if (fd >= 0 && (flags & (FAPPEND | FREAD)) == FAPPEND)
        lseek(fd, 0, SEEK_END);
    return fd;
}

FILE *fopen(const char *path, const char *mode)
{
    int open_flags, flags, fd;
    FILE *stream;

    if (!parse_mode(mode, &open_flags, &flags) ||
        (fd = open_stream(path, open_flags, flags)) < 0)
        return NULL;
    stream = __stdio_new(fd, flags);
    if (!stream)
        close(fd);
    return stream;
}

/* The same stream for another file. Without a path it is the same file with another mode. */
FILE *freopen(const char *path, const char *mode, FILE *stream)
{
    int open_flags, flags, fd, old = stream->fd;
    char own[32];

    fflush(stream);
    if (!path) {
        snprintf(own, sizeof(own), "/proc/self/fd/%d", old);
        path = own;
    }
    if (!parse_mode(mode, &open_flags, &flags) ||
        (fd = open_stream(path, open_flags, flags)) < 0) {
        fclose(stream);
        return NULL;
    }
    /* Programs rely on standard output being descriptor 1. */
    if (fd != old && dup3(fd, old, open_flags & O_CLOEXEC) >= 0) {
        close(fd);
        fd = old;
    }
    reset(stream, fd, flags);
    return stream;
}

int fclose(FILE *stream)
{
    int rc;

    if (!stream)
        return EOF;
    rc = fflush(stream);
    if (stream->fd >= 0 ? close(stream->fd) < 0
                        : stream->io.close && stream->io.close(stream->cookie) != 0)
        rc = EOF;
    if (is_standard(stream)) {
        /* These are not from malloc(), and can be opened again with freopen(). */
        reset(stream, stream->fd, stream->flags);
        return rc;
    }
    WITH_LOCK(&__stdio_list_lock);

    if (stream->next)
        stream->next->previous = stream->previous;
    if (stream->previous)
        stream->previous->next = stream->next;
    else
        __stdio_open_files = stream->next;
    free(stream);
    return rc;
}

int fileno(FILE *stream)
{
    return stream->fd;
}

/* ------------------------------------------------------------- position ----- */

/* What was read ahead of the caller, and would be ahead of the position. */
static off_t ahead(const FILE *stream)
{
    return (off_t)(stream->rend - stream->rpos) + (stream->ungot >= 0);
}

off_t ftello(FILE *stream)
{
    WITH_LOCK(&stream->lock);
    off_t at = __stdio_seek(stream, 0, stream->wpos && (stream->flags & FAPPEND) ? SEEK_END
                                                                              : SEEK_CUR);

    return at < 0 ? -1 : at - ahead(stream) + (off_t)stream->wpos;
}

int fseeko(FILE *stream, off_t offset, int whence)
{
    WITH_LOCK(&stream->lock);

    if (fflush(stream))
        return -1;
    if (whence == SEEK_CUR)
        offset -= ahead(stream);
    if (__stdio_seek(stream, offset, whence) < 0)
        return -1;
    stream->rpos = stream->rend = 0;
    stream->ungot = -1;
    stream->eof = 0;
    return 0;
}

long ftell(FILE *stream)
{
    return (long)ftello(stream);
}

int fseek(FILE *stream, long offset, int whence)
{
    return fseeko(stream, (off_t)offset, whence);
}

void rewind(FILE *stream)
{
    WITH_LOCK(&stream->lock);

    fseeko(stream, 0, SEEK_SET);
    stream->err = 0;
}

int fgetpos(FILE *stream, fpos_t *position)
{
    *position = ftello(stream);
    return *position < 0 ? -1 : 0;
}

int fsetpos(FILE *stream, const fpos_t *position)
{
    return fseeko(stream, *position, SEEK_SET);
}

/* ------------------------------------------------------- other programs ----- */

FILE *popen(const char *command, const char *mode)
{
    bool reads = *mode == 'r';
    int fds[2], own = reads ? 0 : 1;
    FILE *stream;
    pid_t pid;

    if ((*mode != 'r' && *mode != 'w') || pipe2(fds, O_CLOEXEC) < 0) {
        if (*mode != 'r' && *mode != 'w')
            errno = EINVAL;
        return NULL;
    }
    stream = fdopen(fds[own], mode);
    pid = stream ? fork() : -1;
    if (pid == 0) {
        int other = fds[1 - own], standard = reads ? STDOUT_FILENO : STDIN_FILENO;

        if (other == standard)
            fcntl(other, F_SETFD, 0);
        else
            dup2(other, standard);
        execl("/bin/sh", "sh", "-c", command, NULL);
        _exit(127);
    }
    close(fds[1 - own]);
    if (pid < 0) {
        if (stream)
            fclose(stream);
        else
            close(fds[own]);
        return NULL;
    }
    stream->child = pid;
    return stream;
}

int pclose(FILE *stream)
{
    pid_t child = stream->child;
    int status;

    fclose(stream);
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            return -1;
    return status;
}

/* While it waits, ^C is for the command and not for this process. */
int system(const char *command)
{
    struct sigaction ignore = { .sa_handler = SIG_IGN }, old_int, old_quit;
    sigset_t block, before;
    int status = -1;
    pid_t pid;

    if (!command)
        return access("/bin/sh", X_OK) == 0;
    fflush(NULL);
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &before);
    sigaction(SIGINT, &ignore, &old_int);
    sigaction(SIGQUIT, &ignore, &old_quit);
    pid = fork();
    if (pid == 0) {
        sigaction(SIGINT, &old_int, NULL);
        sigaction(SIGQUIT, &old_quit, NULL);
        sigprocmask(SIG_SETMASK, &before, NULL);
        execl("/bin/sh", "sh", "-c", command, NULL);
        _exit(127);
    }
    while (pid > 0 && waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) {
            status = -1;
            break;
        }
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGQUIT, &old_quit, NULL);
    sigprocmask(SIG_SETMASK, &before, NULL);
    return status;
}

int remove(const char *path)
{
    return unlink(path) == 0 || (errno == EISDIR && rmdir(path) == 0) ? 0 : -1;
}
