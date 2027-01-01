/*
 * mktemp.c - make a file or a directory that nobody else has.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>

static bool directory, in_tmp;
static const char *where;

static const struct arg_option options[] = {
    ARG_FLAG('d', "directory", &directory, "a directory, not a file"),
    ARG_FLAG('t', NULL, &in_tmp, "the template is a name in the directory for such files"),
    ARG_STRING('p', "tmpdir", &where, "DIR", "use this directory"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mktemp", .operands = "[template]",
    .summary = "Make a file with a new name, and print it. The template ends with XXXXXX.\n"
               "Without one it is in $TMPDIR or /tmp.",
    .options = options, .max = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *name = count ? argv[0] : "tmp.XXXXXX", *tmp = getenv("TMPDIR");
    char *path;

    if (!where && (in_tmp || !count))
        where = tmp && *tmp ? tmp : "/tmp";
    path = where ? cu_join(where, name) : cu_copy_string(name);
    if (directory ? !mkdtemp(path) : mkstemp(path) < 0) {
        cu_perror("mktemp", path);
        return 1;
    }
    puts(path);
    free(path);
    return cu_finish("mktemp", 0, 1);
}
