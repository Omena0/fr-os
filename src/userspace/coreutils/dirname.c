/*
 * dirname.c - the directory in a path.
 */
#include "util.h"
#include <args.h>
#include <libgen.h>

static const struct arg_program program = {
    .name = "dirname", .operands = "path...",
    .summary = "Print the path without its last part.", .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);

    for (int i = 0; i < count; i++)
        puts(dirname(argv[i]));
    return cu_finish("dirname", 0, 1);
}
