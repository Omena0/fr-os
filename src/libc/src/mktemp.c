/*
 * mktemp.c - files and directories with a name that nobody else has.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#define ATTEMPTS 100

static int open_file(const char *path, int flags)
{
    return open(path, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
}

static int make_directory(const char *path, int flags)
{
    (void)flags;
    return mkdir(path, 0700);
}

/* Nothing is made, and the name can be taken at any time. */
static int only_look(const char *path, int flags)
{
    struct stat st;

    (void)flags;
    if (lstat(path, &st) == 0)
        errno = EEXIST;
    return errno == ENOENT ? 0 : -1;
}

/* Replace the six X ahead of the last `suffix` bytes until nothing has this name. */
static int try_names(char *template, int suffix, int flags, int (*make)(const char *, int))
{
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    size_t length = strlen(template);
    char *x = template + length - suffix - 6;

    if (suffix < 0 || length < (size_t)suffix + 6 || memcmp(x, "XXXXXX", 6)) {
        errno = EINVAL;
        return -1;
    }
    for (int i = 0; i < ATTEMPTS; i++) {
        unsigned char random[6];
        int result;

        if (getentropy(random, sizeof(random)) < 0)
            return -1;
        for (int j = 0; j < 6; j++)
            x[j] = letters[random[j] % (sizeof(letters) - 1)];
        result = make(template, flags);
        if (result >= 0 || errno != EEXIST)
            return result;
    }
    return -1;
}

int mkostemps(char *template, int suffix, int flags)
{
    return try_names(template, suffix, flags, open_file);
}

int mkstemps(char *template, int suffix)
{
    return mkostemps(template, suffix, 0);
}

int mkostemp(char *template, int flags)
{
    return mkostemps(template, 0, flags);
}

int mkstemp(char *template)
{
    return mkostemps(template, 0, 0);
}

char *mkdtemp(char *template)
{
    return try_names(template, 0, 0, make_directory) < 0 ? NULL : template;
}

char *mktemp(char *template)
{
    if (try_names(template, 0, 0, only_look) < 0)
        *template = '\0';
    return template;
}

FILE *tmpfile(void)
{
    char name[] = P_tmpdir "/tmp.XXXXXX";
    int fd = mkostemp(name, O_CLOEXEC);
    FILE *stream;

    if (fd < 0)
        return NULL;
    unlink(name);
    stream = fdopen(fd, "w+");
    if (!stream)
        close(fd);
    return stream;
}

static int is_free(const char *path, int flags)
{
    struct stat st;

    (void)flags;
    if (lstat(path, &st) < 0)
        return errno == ENOENT ? 0 : -1;
    errno = EEXIST;
    return -1;
}

char *tmpnam(char *name)
{
    static char own[L_tmpnam];

    strcpy(name ? name : own, P_tmpdir "/tmp.XXXXXX");
    return try_names(name ? name : own, 0, 0, is_free) < 0 ? NULL : name ? name : own;
}
