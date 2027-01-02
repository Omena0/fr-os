/*
 * umount.c - take filesystems out of the tree.
 */
#include "util.h"
#include <args.h>
#include <sys/mount.h>

static bool lazy;

static const struct arg_option options[] = {
    ARG_FLAG('l', "lazy", &lazy, "take it out now, and end it when nobody uses it"),
    ARG_END
};

static const struct arg_program program = {
    .name = "umount", .operands = "directory...",
    .summary = "Unmount filesystems.",
    .options = options, .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    for (int i = 0; i < count; i++)
        if (umount2(argv[i], lazy ? MNT_DETACH : 0) < 0) {
            cu_perror("umount", argv[i]);
            status = 1;
        }
    return status;
}
