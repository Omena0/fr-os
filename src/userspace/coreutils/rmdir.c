/*
 * rmdir.c - remove empty directories.
 */
#include "util.h"
#include <args.h>
#include <string.h>
#include <unistd.h>

static bool parents;

static const struct arg_option options[] = {
    ARG_FLAG('p', "parents", &parents, "and those that they are in: with a/b/c, also a/b and a"),
    ARG_END
};

static const struct arg_program program = {
    .name = "rmdir", .operands = "directory...", .summary = "Remove empty directories.",
    .options = options, .min = 1, .failure = 1,
};

static bool remove_directory(char *path)
{
    for (;;) {
        size_t length = strlen(path);
        char *slash;

        if (rmdir(path) < 0) {
            cu_perror("rmdir", path);
            return false;
        }
        while (length > 1 && path[length - 1] == '/')
            path[--length] = '\0';
        slash = strrchr(path, '/');
        if (!parents || !slash)
            return true;
        while (slash > path && slash[-1] == '/')
            slash--;
        if (slash == path)
            return true;
        *slash = '\0';
    }
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    for (int i = 0; i < count; i++)
        ok &= remove_directory(argv[i]);
    return !ok;
}
