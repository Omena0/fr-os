/*
 * rmmod.c - remove modules from the kernel.
 */
#include "util.h"
#include <args.h>
#include <sys/module.h>

static const struct arg_program program = {
    .name = "rmmod", .operands = "name...",
    .summary = "Remove modules from the kernel.",
    .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    for (int i = 0; i < count; i++)
        if (delete_module(argv[i], 0) < 0) {
            cu_perror("rmmod", argv[i]);
            status = 1;
        }
    return status;
}
