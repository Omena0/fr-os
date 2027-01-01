/*
 * ftw.c - walking through a tree of files.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*nftw_fn)(const char *path, const struct stat *st, int type, struct FTW *where);
typedef int (*ftw_fn)(const char *path, const struct stat *st, int type);

/* The directories that lead to where the walk is. */
struct above {
    const struct above *up;
    dev_t dev;
    ino_t ino;
};

struct walk {
    nftw_fn fn;
    ftw_fn simple;              /* instead, for ftw() */
    int flags;
    dev_t dev;
    int home;                   /* FTW_CHDIR: where the path is relative to, or -1 */
    char path[PATH_MAX];
};

static int report(struct walk *w, const struct stat *st, int type, struct FTW *where)
{
    int rc = 0;

    if (w->simple)
        return w->simple(w->path, st, type);
    if (w->flags & FTW_CHDIR) {
        char last = w->path[where->base];

        w->path[where->base] = '\0';
        rc = fchdir(w->home);
        if (rc == 0 && where->base)
            rc = chdir(w->path);
        w->path[where->base] = last;
        if (rc < 0)
            return rc;
    }
    rc = w->fn(w->path, st, type, where);
    if ((w->flags & FTW_CHDIR) && fchdir(w->home) < 0)
        return -1;
    return rc;
}

static int type_of(struct walk *w, struct stat *st)
{
    bool physical = w->flags & FTW_PHYS;

    if ((physical ? lstat(w->path, st) : stat(w->path, st)) < 0) {
        if (physical || lstat(w->path, st) < 0 || !S_ISLNK(st->st_mode))
            return FTW_NS;
        return w->simple ? FTW_NS : FTW_SLN;
    }
    return S_ISDIR(st->st_mode) ? FTW_D : S_ISLNK(st->st_mode) ? FTW_SL : FTW_F;
}

/* All names, one after the other, each with its 0. So that the directory does not have to
 * stay open, and can change. */
static char *read_names(DIR *dir, size_t *size)
{
    size_t room = 0;
    char *names = NULL;
    struct dirent *entry;

    *size = 0;
    while ((errno = 0, entry = readdir(dir)) != NULL) {
        size_t length = strlen(entry->d_name) + 1;

        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        if (*size + length > room) {
            char *more = realloc(names, room = (room + length) * 2);

            if (!more)
                break;
            names = more;
        }
        memcpy(names + *size, entry->d_name, length);
        *size += length;
    }
    if (errno) {
        free(names);
        return NULL;
    }
    return names ? names : strdup("");
}

static int walk(struct walk *w, int base, int level, const struct above *up);

static int walk_directory(struct walk *w, DIR *dir, int level, const struct above *here)
{
    size_t length = strlen(w->path), size;
    char *names = read_names(dir, &size);
    int rc = names ? 0 : -1;

    closedir(dir);
    if (length && w->path[length - 1] != '/')
        w->path[length++] = '/';
    for (size_t at = 0; rc == 0 && at < size; at += strlen(names + at) + 1) {
        if (length + strlen(names + at) >= sizeof(w->path)) {
            errno = ENAMETOOLONG;
            rc = -1;
            break;
        }
        strcpy(w->path + length, names + at);
        rc = walk(w, (int)length, level, here);
    }
    free(names);
    return rc;
}

/* What is at w->path, and below it. */
static int walk(struct walk *w, int base, int level, const struct above *up)
{
    struct FTW where = { base, level };
    size_t length = strlen(w->path);
    struct stat st = { 0 };
    int type = type_of(w, &st), rc = 0;
    struct above here = { up, st.st_dev, st.st_ino };
    DIR *dir;

    if (type == FTW_NS && level == 0)
        return -1;
    if ((w->flags & FTW_MOUNT) && type != FTW_NS && level && st.st_dev != w->dev)
        return 0;
    if (type != FTW_D)
        return report(w, &st, type, &where);
    for (const struct above *a = up; a; a = a->up)
        if (a->dev == here.dev && a->ino == here.ino)
            return 0;                       /* a link that leads back */
    w->dev = level ? w->dev : st.st_dev;

    dir = opendir(w->path);
    if (!dir)
        return errno == EACCES ? report(w, &st, FTW_DNR, &where) : -1;
    if (!(w->flags & FTW_DEPTH))
        rc = report(w, &st, FTW_D, &where);
    if (rc == 0)
        rc = walk_directory(w, dir, level + 1, &here);
    else
        closedir(dir);
    w->path[length] = '\0';
    if (rc == 0 && (w->flags & FTW_DEPTH))
        rc = report(w, &st, FTW_DP, &where);
    return rc;
}

static int start(const char *path, nftw_fn fn, ftw_fn simple, int flags)
{
    size_t length = strlen(path), end = length;
    struct walk *w;
    int rc;

    if (!length || length >= PATH_MAX) {
        errno = length ? ENAMETOOLONG : ENOENT;
        return -1;
    }
    w = malloc(sizeof(*w));
    if (!w)
        return -1;
    w->fn = fn;
    w->simple = simple;
    w->flags = flags;
    w->home = flags & FTW_CHDIR ? open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    strcpy(w->path, path);
    while (end > 1 && path[end - 1] == '/')
        end--;
    while (end > 0 && path[end - 1] != '/')
        end--;
    rc = (flags & FTW_CHDIR) && w->home < 0 ? -1 : walk(w, (int)end, 0, NULL);
    if (w->home >= 0)
        close(w->home);
    free(w);
    return rc;
}

/* Only one directory is open at a time, so any number of descriptors is enough. */
int nftw(const char *path, nftw_fn fn, int fds, int flags)
{
    (void)fds;
    return start(path, fn, NULL, flags);
}

int ftw(const char *path, ftw_fn fn, int fds)
{
    (void)fds;
    return start(path, NULL, fn, 0);
}
