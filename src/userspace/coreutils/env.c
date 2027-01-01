/*
 * env.c - print the environment, or run a command with another one.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool empty, zero_ends;
static const char *directory;

static void remove_variable(const char *name)
{
    if (unsetenv(name) < 0) {
        cu_perror("env", name);
        exit(125);
    }
}

static const struct arg_option options[] = {
    ARG_FLAG('i', "ignore-environment", &empty, "start without any variables"),
    ARG_CALL('u', "unset", remove_variable, "NAME", "leave this variable out"),
    ARG_STRING('C', "chdir", &directory, "DIR", "run the command in this directory"),
    ARG_FLAG('0', "null", &zero_ends, "lines end with a 0 and not a newline"),
    ARG_END
};

static const struct arg_program program = {
    .name = "env", .operands = "[name=value...] [command [argument...]]",
    .summary = "Run a command with other variables, or print them without a command.",
    .options = options, .command = true, .failure = 125,
};

int main(int argc, char **argv)
{
    args_parse(&program, argc, &argv);
    if (empty)
        clearenv();
    for (; *argv && strchr(*argv, '='); argv++)
        if (putenv(*argv) < 0) {
            cu_perror("env", *argv);
            return 125;
        }
    if (directory && chdir(directory) < 0) {
        cu_perror("env", directory);
        return 125;
    }
    if (*argv) {
        execvp(*argv, argv);
        cu_perror("env", *argv);
        return errno == ENOENT ? 127 : 126;
    }
    for (char **e = environ; e && *e; e++) {
        fputs(*e, stdout);
        putchar(zero_ends ? '\0' : '\n');
    }
    return cu_finish("env", 0, 125);
}
