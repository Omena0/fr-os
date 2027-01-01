/*
 * pwd.c - print the current directory.
 */
#include "util.h"
#include <args.h>
#include <limits.h>
#include <unistd.h>

static bool unused;

static const struct arg_option options[] = {
    ARG_FLAG('P', "physical", &unused, "without links, as it always is. In the shell it is not"),
    ARG_END
};

static const struct arg_program program = {
    .name = "pwd", .summary = "Print the current directory.", .options = options, .max = -1,
    .failure = 1,
};

int main(int argc, char **argv)
{
    char path[PATH_MAX];

    args_parse(&program, argc, &argv);
    if (!getcwd(path, sizeof(path))) {
        cu_perror("pwd", NULL);
        return 1;
    }
    puts(path);
    return cu_finish("pwd", 0, 1);
}
