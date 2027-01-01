/*
 * mv.c - rename files, or move them into a directory.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool force, ask, never_replace, newer, verbose;
static const char *directory;

static const struct arg_option options[] = {
    ARG_FLAG('f', "force", &force, "do not ask"),
    ARG_FLAG('i', "interactive", &ask, "ask before something is replaced"),
    ARG_FLAG('n', "no-clobber", &never_replace, "replace nothing"),
    ARG_FLAG('u', "update", &newer, "replace only what is older"),
    ARG_FLAG('v', "verbose", &verbose, "say what is moved"),
    ARG_STRING('t', "target-directory", &directory, "DIR", "move all operands into this"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mv", .operands = "source... target",
    .summary = "Rename a file, or move several files into a directory.",
    .options = options, .min = 1, .failure = 1,
};

/* To another filesystem it has to be copied. */
static bool copy_and_remove(const char *from, const char *to, bool exists)
{
    struct copy copy = {
        .program = "mv", .recursive = true, .keep = true, .keep_links = true, .force = true,
    };

    if (exists && (cu_is_directory(to) ? rmdir(to) : unlink(to)) < 0) {
        cu_perror("mv", to);
        return false;
    }
    return cu_copy(&copy, from, to, 0) && cu_remove("mv", from);
}

static bool move(const char *from, const char *to)
{
    struct stat st, old;
    bool exists;

    if (lstat(from, &st) < 0) {
        cu_perror("mv", from);
        return false;
    }
    exists = lstat(to, &old) == 0;
    if (exists) {
        if (st.st_dev == old.st_dev && st.st_ino == old.st_ino) {
            fprintf(stderr, "mv: %s and %s are the same file\n", from, to);
            return false;
        }
        if (never_replace || (newer && st.st_mtim.tv_sec <= old.st_mtim.tv_sec))
            return true;
        if (!force && (ask || (isatty(STDIN_FILENO) && !S_ISLNK(old.st_mode) &&
                               eaccess(to, W_OK) < 0)) &&
            !cu_confirm("mv: replace '%s'%s? ", to, ask ? "" : ", which is write-protected"))
            return true;
    }
    if (rename(from, to) < 0 && (errno != EXDEV || !copy_and_remove(from, to, exists))) {
        if (errno != EXDEV)
            cu_perror("mv", to);
        return false;
    }
    if (verbose)
        printf("renamed '%s' -> '%s'\n", from, to);
    return true;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    if (!directory) {
        if (count < 2)
            args_fail(&program, "where should %s go", argv[0]);
        if (count > 2 || cu_is_directory(argv[count - 1]))
            directory = argv[--count];
    }
    if (!directory)
        return !move(argv[0], argv[1]);
    if (!cu_is_directory(directory))
        args_fail(&program, "%s is not a directory", directory);
    for (int i = 0; i < count; i++) {
        char *to = cu_target(directory, argv[i]);

        ok &= move(argv[i], to);
        free(to);
    }
    return cu_finish("mv", !ok, 1);
}
