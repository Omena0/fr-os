/*
 * rmmod.c - remove modules from the kernel: rmmod name...
 */
#include "util.h"
#include <sys/module.h>

int main(int argc, char **argv)
{
    int rc = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: rmmod name...\n");
        return 1;
    }
    for (int i = 1; i < argc; i++)
        if (delete_module(argv[i], 0) < 0) {
            cu_perror("rmmod", argv[i]);
            rc = 1;
        }
    return rc;
}
