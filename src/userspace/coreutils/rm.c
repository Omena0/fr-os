/*
 * rm.c - remove files.
 */
#include "util.h"
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <args.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* When to ask. WHEN_PROTECTED: if it cannot be written, and somebody is there to answer. */
enum { WHEN_PROTECTED, WHEN_NEVER, WHEN_ALWAYS };

static bool directories, recursive, verbose;
static int when = WHEN_PROTECTED;
static int status;

static void failed(const char *path)
{
    cu_perror("rm", path);
    status = 1;
}

static bool confirmed(const char *path, const struct stat *st, const char *what)
{
    if (when == WHEN_NEVER)
        return true;
    if (when == WHEN_ALWAYS || (isatty(STDIN_FILENO) && !S_ISLNK(st->st_mode) && eaccess(path, W_OK) < 0))
        return cu_confirm("rm: %s '%s'%s? ", what, path, when == WHEN_ALWAYS ? "" : ", which is write-protected");
    return true;
}

static void remove_one(const char *path, bool is_directory)
{
    if ((is_directory ? rmdir(path) : unlink(path)) < 0) {
        if (when != WHEN_NEVER || errno != ENOENT)
            failed(path);
    } else if (verbose) {
        printf("removed %s'%s'\n", is_directory ? "directory " : "", path);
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
        if (when != WHEN_NEVER || (errno != ENOENT && errno != ENOTDIR))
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

static const struct arg_option options[] = {
    ARG_FLAG('r', "recursive", &recursive, "directories with everything in them"),
    ARG_FLAG('R', NULL, &recursive, "the same"),
    ARG_CHOICE('f', "force", &when, WHEN_NEVER, "never ask, and a missing file is no error"),
    ARG_CHOICE('i', "interactive", &when, WHEN_ALWAYS, "ask about each of them"),
    ARG_FLAG('d', "dir", &directories, "also empty directories"),
    ARG_FLAG('v', "verbose", &verbose, "say what is removed"),
    ARG_END
};

static const struct arg_program program = {
    .name = "rm", .operands = "file...", .summary = "Remove files.", .options = options,
    .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);

    if (!count && when != WHEN_NEVER)
        args_fail(&program, "nothing to remove");
    for (int i = 0; i < count; i++)
        remove_path(argv[i]);
    return cu_finish("rm", status, 1);
}
