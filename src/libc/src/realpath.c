/*
 * realpath.c - a path without links, "." and "..".
 */
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_LINKS 40

/* `out` is NULL, for memory from malloc(), or has room for PATH_MAX bytes. */
char *realpath(const char *path, char *out)
{
    char done[PATH_MAX], rest[PATH_MAX], target[PATH_MAX];
    size_t length = 0;
    int links = 0;

    if (!path || !*path) {
        errno = path ? ENOENT : EINVAL;
        return NULL;
    }
    if (strlcpy(rest, path, sizeof(rest)) >= sizeof(rest)) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    if (*path != '/') {
        if (!getcwd(done, sizeof(done)))
            return NULL;
        length = strlen(done);
        if (length == 1)
            length = 0;
    }
    /* `done` has no slash at the end, so the root is "". */
    while (*rest) {
        char *part = rest + strspn(rest, "/"), *end = part + strcspn(part, "/");
        size_t n = (size_t)(end - part), before = length;
        bool more = *end == '/';
        ssize_t link;

        if (!n)
            break;
        if (n == 2 && !memcmp(part, "..", 2)) {
            while (length && done[--length] != '/')
                ;
        } else if (n != 1 || *part != '.') {
            if (length + n + 2 > sizeof(done)) {
                errno = ENAMETOOLONG;
                return NULL;
            }
            done[length] = '/';
            memcpy(done + length + 1, part, n);
            length += n + 1;
            done[length] = '\0';
            link = readlink(done, target, sizeof(target) - 1);
            if (link >= 0) {
                /* What it says comes ahead of what is left. */
                if (++links > MAX_LINKS || (size_t)link + strlen(end) + 1 > sizeof(rest)) {
                    errno = links > MAX_LINKS ? ELOOP : ENAMETOOLONG;
                    return NULL;
                }
                length = *target == '/' ? 0 : before;
                memmove(rest + link, end, strlen(end) + 1);
                memcpy(rest, target, (size_t)link);
                continue;
            }
            /* EINVAL is for something that is no link. */
            if (errno != EINVAL)
                return NULL;
            if (more && access(done, F_OK) < 0)
                return NULL;
        }
        memmove(rest, end, strlen(end) + 1);
    }
    if (!length)
        done[length++] = '/';
    done[length] = '\0';
    return out ? strcpy(out, done) : strdup(done);
}
