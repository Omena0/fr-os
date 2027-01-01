/*
 * basename.c - the last part of a path.
 */
#include "util.h"
#include <args.h>
#include <string.h>

static bool several;
static const char *suffix;

static const struct arg_option options[] = {
    ARG_FLAG('a', "multiple", &several, "all operands are paths"),
    ARG_STRING('s', "suffix", &suffix, "TEXT", "leave this out at the end. Implies -a"),
    ARG_END
};

static const struct arg_program program = {
    .name = "basename", .operands = "path [suffix]",
    .summary = "Print the last part of a path, without its directory.",
    .options = options, .min = 1, .failure = 1,
};

static void print(char *path)
{
    size_t length = strlen(path), end = suffix ? strlen(suffix) : 0;
    const char *name;

    while (length > 1 && path[length - 1] == '/')
        path[--length] = '\0';
    name = strrchr(path, '/');
    name = name && name[1] ? name + 1 : path;
    length = strlen(name);
    if (end && length > end && !strcmp(name + length - end, suffix))
        length -= end;
    printf("%.*s\n", (int)length, name);
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);

    if (!several && !suffix) {
        if (count > 2)
            args_fail(&program, "%s is too much", argv[2]);
        suffix = count == 2 ? argv[1] : NULL;
        count = 1;
    }
    for (int i = 0; i < count; i++)
        print(argv[i]);
    return cu_finish("basename", 0, 1);
}
