/*
 * files.c - copying and removing, for cp and mv.
 */
#include "util.h"
#include "files.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *cu_join(const char *dir, const char *name)
{
    size_t length = strlen(dir) + strlen(name) + 2;
    char *path = cu_allocate(length);

    snprintf(path, length, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
    return path;
}

char *cu_target(const char *dir, const char *from)
{
    size_t end = strlen(from), start;
    char *name, *path;

    while (end > 1 && from[end - 1] == '/')
        end--;
    for (start = end; start && from[start - 1] != '/'; start--)
        ;
    name = cu_copy_string(from + start);
    name[end - start] = '\0';
    path = cu_join(dir, name);
    free(name);
    return path;
}

char *cu_read_link(const char *path)
{
    char target[4096];
    ssize_t n = readlink(path, target, sizeof(target) - 1);

    if (n < 0)
        return NULL;
    target[n] = '\0';
    return cu_copy_string(target);
}

char *cu_resolve(const char *path)
{
    char *resolved = realpath(path, NULL), *copy, *dir;

    if (resolved || errno != ENOENT)
        return resolved;
    /* Only the last part may be missing. */
    copy = cu_copy_string(path);
    dir = realpath(dirname(copy), NULL);
    free(copy);
    if (!dir)
        return NULL;
    resolved = cu_target(dir, path);
    free(dir);
    return resolved;
}

bool cu_is_directory(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool failed(const struct copy *copy, const char *path)
{
    cu_perror(copy->program, path);
    return false;
}

/* Owner, permissions and times. The owner can only be kept by root, which is no error. */
static bool keep_attributes(const struct copy *copy, const char *to, const struct stat *st)
{
    struct timespec times[2] = { st->st_atim, st->st_mtim };
    mode_t mode = st->st_mode & 07777;

    if (utimensat(AT_FDCWD, to, times, AT_SYMLINK_NOFOLLOW) < 0)
        return failed(copy, to);
    if (lchown(to, st->st_uid, st->st_gid) < 0) {
        if (errno != EPERM)
            return failed(copy, to);
        mode &= 0777;           /* a set-user-ID bit would be for somebody else */
    }
    if (!S_ISLNK(st->st_mode) && chmod(to, mode) < 0)
        return failed(copy, to);
    return true;
}

static bool copy_data(struct copy *copy, const char *from, const char *to, const struct stat *st)
{
    int in = open(from, O_RDONLY | O_CLOEXEC), out;
    bool ok;

    if (in < 0)
        return failed(copy, from);
    out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st->st_mode & 0777);
    if (out < 0 && copy->force && unlink(to) == 0)
        out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st->st_mode & 0777);
    if (out < 0) {
        failed(copy, to);
        close(in);
        return false;
    }
    ok = cu_copy_fd(in, out) == 0;
    /* On some filesystems it is close() that says that the disk is full. */
    if (close(out) < 0)
        ok = false;
    if (!ok)
        failed(copy, to);
    close(in);
    return ok;
}

/* Whether `to` is in the directory `from`, or would be. */
static bool is_inside(const char *from, const char *to)
{
    char *outer = realpath(from, NULL), *inner = cu_resolve(to);
    size_t length = outer ? strlen(outer) : 0;
    bool inside = outer && inner && !strncmp(inner, outer, length) &&
                  (inner[length] == '/' || !inner[length] || length == 1);

    free(outer);
    free(inner);
    return inside;
}

static bool copy_directory(struct copy *copy, const char *from, const char *to,
                           const struct stat *st, bool exists, int level)
{
    struct dirent *entry;
    bool ok = true;
    DIR *dir;

    if (!level && is_inside(from, to)) {
        fprintf(stderr, "%s: %s: cannot be copied into itself\n", copy->program, from);
        return false;
    }
    dir = opendir(from);
    if (!dir)
        return failed(copy, from);
    /* It has to be writable until everything is in it. */
    if (!exists && mkdir(to, (st->st_mode & 0777) | 0700) < 0) {
        closedir(dir);
        return failed(copy, to);
    }
    while (errno = 0, (entry = readdir(dir)) != NULL) {
        char *a, *b;

        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        a = cu_join(from, entry->d_name);
        b = cu_join(to, entry->d_name);
        ok &= cu_copy(copy, a, b, level + 1);
        free(a);
        free(b);
    }
    if (errno)
        ok = failed(copy, from);
    closedir(dir);
    if (!exists && !copy->keep) {
        mode_t mask = umask(0);

        umask(mask);
        if (chmod(to, st->st_mode & 0777 & ~mask) < 0)
            ok = failed(copy, to);
    }
    return ok;
}

/* Whether what is there may be replaced. */
static bool may_replace(const struct copy *copy, const char *to, const struct stat *from,
                        const struct stat *old)
{
    if (copy->never_replace)
        return false;
    if (copy->newer && (from->st_mtim.tv_sec < old->st_mtim.tv_sec ||
                        (from->st_mtim.tv_sec == old->st_mtim.tv_sec &&
                         from->st_mtim.tv_nsec <= old->st_mtim.tv_nsec)))
        return false;
    return !copy->ask || cu_confirm("%s: replace '%s'? ", copy->program, to);
}

bool cu_copy(struct copy *copy, const char *from, const char *to, int level)
{
    bool follow = copy->follow || (!copy->recursive && !copy->keep_links);
    struct stat st, old, itself;
    bool exists, ok;
    char *target;

    if ((follow ? stat : lstat)(from, &st) < 0)
        return failed(copy, from);
    exists = lstat(to, &old) == 0;
    if (S_ISDIR(st.st_mode)) {
        if (!copy->recursive) {
            fprintf(stderr, "%s: %s: is a directory, which needs -r\n", copy->program, from);
            return false;
        }
        if (exists && stat(to, &old) == 0 && !S_ISDIR(old.st_mode)) {
            errno = ENOTDIR;
            return failed(copy, to);
        }
        ok = copy_directory(copy, from, to, &st, exists, level);
    } else {
        if (stat(to, &itself) == 0 && itself.st_dev == st.st_dev && itself.st_ino == st.st_ino &&
            !(S_ISLNK(old.st_mode) && S_ISLNK(st.st_mode))) {
            fprintf(stderr, "%s: %s and %s are the same file\n", copy->program, from, to);
            return false;
        }
        if (exists && S_ISDIR(old.st_mode)) {
            errno = EISDIR;
            return failed(copy, to);
        }
        if (exists && !may_replace(copy, to, &st, &old))
            return true;
        if (S_ISREG(st.st_mode) || (!copy->recursive && !S_ISLNK(st.st_mode))) {
            ok = copy_data(copy, from, to, &st);
        } else {
            if (!S_ISLNK(st.st_mode)) {
                fprintf(stderr, "%s: %s: is a device or a pipe, and not copied\n",
                        copy->program, from);
                return false;
            }
            if (exists && unlink(to) < 0)
                return failed(copy, to);
            target = cu_read_link(from);
            ok = target && symlink(target, to) == 0;
            free(target);
            if (!ok)
                failed(copy, to);
        }
    }
    if (ok && copy->keep)
        ok = keep_attributes(copy, to, &st);
    if (ok && copy->verbose)
        printf("'%s' -> '%s'\n", from, to);
    return ok;
}

bool cu_remove(const char *program, const char *path)
{
    struct dirent *entry;
    bool ok = true;
    DIR *dir;

    if (unlink(path) == 0)
        return true;
    if (errno != EISDIR && errno != EPERM) {
        cu_perror(program, path);
        return false;
    }
    dir = opendir(path);
    if (!dir) {
        cu_perror(program, path);
        return false;
    }
    while ((entry = readdir(dir)) != NULL) {
        char *full;

        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        full = cu_join(path, entry->d_name);
        ok &= cu_remove(program, full);
        free(full);
    }
    closedir(dir);
    if (ok && rmdir(path) < 0) {
        cu_perror(program, path);
        ok = false;
    }
    return ok;
}
