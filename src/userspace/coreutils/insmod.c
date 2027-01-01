/*
 * insmod.c - load a module into the kernel: insmod name|file.ko [parameter=value]...
 *
 * A name without a slash or .ko is a module of /lib/modules. What it needs is loaded too.
 */
#include "util.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/module.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    char path[256], params[1024] = "";
    size_t length;
    int fd, rc;

    if (argc < 2) {
        fprintf(stderr, "usage: insmod name|file.ko [parameter=value]...\n");
        return 1;
    }
    length = strlen(argv[1]);
    snprintf(path, sizeof(path),
             strchr(argv[1], '/') || (length > 3 && !strcmp(argv[1] + length - 3, ".ko"))
                 ? "%s" : "/lib/modules/%s.ko", argv[1]);
    for (int i = 2; i < argc; i++) {
        size_t used = strlen(params);
        char *equals = strchr(argv[i], '=');

        /* The shell has taken the quotes off. */
        if (equals && strchr(equals, ' '))
            rc = snprintf(params + used, sizeof(params) - used, "%.*s=\"%s\" ",
                          (int)(equals - argv[i]), argv[i], equals + 1);
        else
            rc = snprintf(params + used, sizeof(params) - used, "%s ", argv[i]);
        if (rc < 0 || (size_t)rc >= sizeof(params) - used) {
            fprintf(stderr, "insmod: too many parameters\n");
            return 1;
        }
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        cu_perror("insmod", path);
        return 1;
    }
    rc = finit_module(fd, params, 0);
    if (rc < 0)
        cu_perror("insmod", argv[1]);
    close(fd);
    return rc < 0;
}
