/*
 * sync.c - write everything to the disks.
 */
#include "util.h"
#include <args.h>
#include <fcntl.h>
#include <unistd.h>

static const struct arg_program program = {
    .name = "sync", .operands = "[file...]",
    .summary = "Write what is only in memory to the disks: everything, or these files.",
    .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    if (!count)
        sync();
    for (int i = 0; i < count; i++) {
        int fd = open(argv[i], O_RDONLY);

        if (fd < 0 || fsync(fd) < 0) {
            cu_perror("sync", argv[i]);
            status = 1;
        }
        if (fd >= 0)
            close(fd);
    }
    return status;
}
