/*
 * cp.c - copy files and directories.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>

static struct copy copy = { .program = "cp" };
static bool archive;
static const char *directory;

static const struct arg_option options[] = {
    ARG_FLAG('r', "recursive", &copy.recursive, "directories with everything in them"),
    ARG_FLAG('R', NULL, &copy.recursive, "the same"),
    ARG_FLAG('a', "archive", &archive, "the same as -rpP: an exact copy"),
    ARG_FLAG('p', "preserve", &copy.keep, "keep owner, permissions and times"),
    ARG_FLAG('P', "no-dereference", &copy.keep_links, "copy links themselves, as -r does"),
    ARG_FLAG('L', "dereference", &copy.follow, "copy what links lead to"),
    ARG_FLAG('f', "force", &copy.force, "replace files that cannot be written"),
    ARG_FLAG('i', "interactive", &copy.ask, "ask before something is replaced"),
    ARG_FLAG('n', "no-clobber", &copy.never_replace, "replace nothing"),
    ARG_FLAG('u', "update", &copy.newer, "replace only what is older"),
    ARG_FLAG('v', "verbose", &copy.verbose, "say what is copied"),
    ARG_STRING('t', "target-directory", &directory, "DIR", "copy all operands into this"),
    ARG_END
};

static const struct arg_program program = {
    .name = "cp", .operands = "source... target",
    .summary = "Copy a file, or several files into a directory.",
    .options = options, .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    if (archive)
        copy.recursive = copy.keep = copy.keep_links = true;
    if (!directory) {
        if (count < 2)
            args_fail(&program, "where should %s go", argv[0]);
        if (count > 2 || cu_is_directory(argv[count - 1]))
            directory = argv[--count];
    }
    if (!directory)
        return !cu_copy(&copy, argv[0], argv[1], 0);
    if (!cu_is_directory(directory))
        args_fail(&program, "%s is not a directory", directory);
    for (int i = 0; i < count; i++) {
        char *to = cu_target(directory, argv[i]);

        ok &= cu_copy(&copy, argv[i], to, 0);
        free(to);
    }
    return cu_finish("cp", !ok, 1);
}
