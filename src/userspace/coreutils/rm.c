/*
 * rm.c - remove files: rm [-dfirRv] file...
 *
 *   -d  empty directories too
 *   -f  say nothing about files that do not exist, and do not ask
 *   -i  ask about each file
 *   -r  directories with everything in them (also -R)
 *   -v  say what was removed
 *
 * Without -i or -f it asks about files that cannot be written, if somebody is there to answer.
 */
#include "util.h"
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <getopt.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool directories, force, ask, recursive, verbose;
static int status;

static void failed(const char *path)
{
    cu_perror("rm", path);
    status = 1;
}

static bool confirmed(const char *path, const struct stat *st, const char *what)
{
    if (force)
        return true;
    if (ask || (isatty(STDIN_FILENO) && !S_ISLNK(st->st_mode) && eaccess(path, W_OK) < 0))
        return cu_confirm("rm: %s '%s'%s? ", what, path, ask ? "" : ", which is write-protected");
    return true;
}

static void remove_one(const char *path, bool is_directory)
{
    if ((is_directory ? rmdir(path) : unlink(path)) < 0) {
        if (!force || errno != ENOENT)
            failed(path);
    } else if (verbose) {
        printf("removed '%s'\n", path);
    }
}

static int visit(const char *path, const struct stat *st, int type, struct FTW *where)
{
    (void)where;
    if (type == FTW_DNR && rmdir(path) < 0) {
        errno = EACCES;             /* whatever is in it */
        failed(path);
    } else if (type == FTW_NS) {
        failed(path);
    } else if (type != FTW_DNR && confirmed(path, st, "remove")) {
        remove_one(path, type == FTW_DP);
    }
    return 0;                       /* go on with the others */
}

/* Nobody wants these to go away, and "rm -r .*" should not do it. */
static bool is_special(const char *path)
{
    size_t length = strlen(path);
    const char *name;

    while (length > 1 && path[length - 1] == '/')
        length--;
    for (name = path + length; name > path && name[-1] != '/'; name--)
        ;
    length -= (size_t)(name - path);
    return length == 0 || (length == 1 && (*name == '.' || *name == '/')) ||
           (length == 2 && !strncmp(name, "..", 2));
}

static void remove_path(const char *path)
{
    struct stat st;

    if (lstat(path, &st) < 0) {
        if (!force || (errno != ENOENT && errno != ENOTDIR))
            failed(path);
    } else if (!S_ISDIR(st.st_mode)) {
        if (confirmed(path, &st, "remove"))
            remove_one(path, false);
    } else if (is_special(path)) {
        fprintf(stderr, "rm: %s: not removed\n", path);
        status = 1;
    } else if (recursive) {
        if (nftw(path, visit, 16, FTW_PHYS | FTW_DEPTH) < 0)
            failed(path);
    } else if (directories) {
        if (confirmed(path, &st, "remove"))
            remove_one(path, true);
    } else {
        errno = EISDIR;
        failed(path);
    }
}

int main(int argc, char **argv)
{
    int opt;

    while ((opt = getopt(argc, argv, "dfirRv")) != -1) {
        switch (opt) {
        case 'd': directories = true; break;
        case 'f': force = true; ask = false; break;
        case 'i': ask = true; force = false; break;
        case 'r':
        case 'R': recursive = true; break;
        case 'v': verbose = true; break;
        default:  optind = argc; force = false;
        }
    }
    if (optind == argc && !force) {
        fprintf(stderr, "usage: rm [-dfirRv] file...\n");
        return 2;
    }
    for (int i = optind; i < argc; i++)
        remove_path(argv[i]);
    return status;
}
