/*
 * realpath.c - paths from the root, without links, "." and "..".
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>

static const struct arg_program program = {
    .name = "realpath", .operands = "path...",
    .summary = "Print the path from the root, without links, \".\" and \"..\".",
    .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    for (int i = 0; i < count; i++) {
        char *path = cu_resolve(argv[i]);

        if (path) {
            puts(path);
        } else {
            cu_perror("realpath", argv[i]);
            status = 1;
        }
        free(path);
    }
    return cu_finish("realpath", status, 1);
}
