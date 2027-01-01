/*
 * readlink.c - what a symbolic link leads to.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>

static bool resolve, no_newline;

static const struct arg_option options[] = {
    ARG_FLAG('f', "canonicalize", &resolve, "follow all links, as realpath does"),
    ARG_FLAG('e', NULL, &resolve, "the same"),
    ARG_FLAG('n', "no-newline", &no_newline, "no newline at the end"),
    ARG_END
};

static const struct arg_program program = {
    .name = "readlink", .operands = "link...",
    .summary = "Print what a symbolic link leads to.",
    .options = options, .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    for (int i = 0; i < count; i++) {
        char *target = resolve ? cu_resolve(argv[i]) : cu_read_link(argv[i]);

        if (target)
            printf("%s%s", target, no_newline && count == 1 ? "" : "\n");
        else
            status = 1;         /* without a message, as scripts use it to find out */
        free(target);
    }
    return cu_finish("readlink", status, 1);
}
