/*
 * ln.c - give a file another name, or make a symbolic link.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static bool symbolic, force, as_file, verbose;

static const struct arg_option options[] = {
    ARG_FLAG('s', "symbolic", &symbolic, "a link that only has the path in it"),
    ARG_FLAG('f', "force", &force, "replace what has the name already"),
    ARG_FLAG('n', "no-dereference", &as_file, "a link to a directory is a name as any other"),
    ARG_FLAG('v', "verbose", &verbose, "say what is made"),
    ARG_END
};

static const struct arg_program program = {
    .name = "ln", .operands = "target... [name]",
    .summary = "Give a file another name. The name can be a directory for several of them.",
    .options = options, .min = 1, .failure = 1,
};

static bool make_link(const char *target, const char *name)
{
    struct stat st, old;

    if (force && lstat(name, &old) == 0) {
        if (!symbolic && stat(target, &st) == 0 && st.st_dev == old.st_dev &&
            st.st_ino == old.st_ino)
            return true;
        if (unlink(name) < 0) {
            cu_perror("ln", name);
            return false;
        }
    }
    if ((symbolic ? symlink : link)(target, name) < 0) {
        cu_perror("ln", symbolic || lstat(target, &st) == 0 ? name : target);
        return false;
    }
    if (verbose)
        printf("'%s' %s '%s'\n", name, symbolic ? "->" : "=>", target);
    return true;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *directory = NULL;
    struct stat st;
    bool ok = true;

    if (count == 1)
        directory = ".";
    else if (count > 2 || (cu_is_directory(argv[count - 1]) &&
                           !(as_file && lstat(argv[count - 1], &st) == 0 && S_ISLNK(st.st_mode))))
        directory = argv[--count];
    if (!directory)
        return !make_link(argv[0], argv[1]);
    if (!cu_is_directory(directory))
        args_fail(&program, "%s is not a directory", directory);
    for (int i = 0; i < count; i++) {
        char *name = cu_target(directory, argv[i]);

        ok &= make_link(argv[i], name);
        free(name);
    }
    return cu_finish("ln", !ok, 1);
}
