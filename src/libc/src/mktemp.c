/*
 * mktemp.c - files and directories with a name that nobody else has.
 */
#include <errno.h>
#include <fcntl.h>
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
