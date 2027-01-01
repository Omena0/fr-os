/*
 * umount.c - unmount filesystems: umount [-l] directory...
 *
 *   -l  take it out of the tree now, and end it when nobody uses it any more
 */
#include "util.h"
#include <getopt.h>
#include <sys/mount.h>

int main(int argc, char **argv)
{
    int flags = 0, rc = 0, c;

    while ((c = getopt(argc, argv, "l")) != -1) {
        if (c != 'l')
            return 1;
        flags |= MNT_DETACH;
    }
    if (optind == argc) {
        fprintf(stderr, "usage: umount [-l] directory...\n");
        return 1;
    }
    for (int i = optind; i < argc; i++) {
        if (umount2(argv[i], flags) < 0) {
            cu_perror("umount", argv[i]);
            rc = 1;
        }
    }
    return rc;
}
