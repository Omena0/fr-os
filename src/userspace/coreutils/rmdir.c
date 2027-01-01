/*
 * rmdir.c - remove empty directories: rmdir [-p] directory...
 *
 *   -p  and then those that they are in: with a/b/c, also a/b and a
 */
#include "util.h"
#include <getopt.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

static bool remove_with_parents(char *path, bool parents)
{
    for (;;) {
        size_t length = strlen(path);
        char *slash;

        if (rmdir(path) < 0) {
            cu_perror("rmdir", path);
            return false;
        }
        while (length > 1 && path[length - 1] == '/')
            path[--length] = '\0';
        slash = strrchr(path, '/');
        if (!parents || !slash)
            return true;
        while (slash > path && slash[-1] == '/')
            slash--;
        if (slash == path)
            return true;
        *slash = '\0';
    }
}

int main(int argc, char **argv)
{
    bool parents = false;
    int opt, rc = 0;

    while ((opt = getopt(argc, argv, "p")) != -1) {
        if (opt != 'p')
            return 2;
        parents = true;
    }
    if (optind == argc) {
        fprintf(stderr, "usage: rmdir [-p] directory...\n");
        return 2;
    }
    for (int i = optind; i < argc; i++)
        if (!remove_with_parents(argv[i], parents))
            rc = 1;
    return rc;
}
