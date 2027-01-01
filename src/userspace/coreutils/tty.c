/*
 * tty.c - the name of the terminal.
 */
#include "util.h"
#include <args.h>
#include <unistd.h>

static bool silent;

static const struct arg_option options[] = {
    ARG_FLAG('s', "silent", &silent, "print nothing, only the exit status"),
    ARG_END
};

static const struct arg_program program = {
    .name = "tty", .summary = "Print the name of the terminal. The status is 1 if there is none.",
    .options = options, .max = -1,
};

int main(int argc, char **argv)
{
    const char *name;

    args_parse(&program, argc, &argv);
    name = ttyname(STDIN_FILENO);
    if (!silent)
        puts(name ? name : "not a tty");
    return cu_finish("tty", !name, 3);
}
