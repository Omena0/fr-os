/*
 * insmod.c - load a module into the kernel.
 */
#include "util.h"
#include <args.h>
#include <fcntl.h>
#include <string.h>
#include <sys/module.h>
#include <unistd.h>

static const struct arg_program program = {
    .name = "insmod", .operands = "name|file.ko [parameter=value...]",
    .summary = "Load a module, and those that it needs. A name is one of /lib/modules.",
    .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    char path[256], params[1024] = "";
    size_t length;
    int fd, rc;
    int count = args_parse(&program, argc, &argv);

    length = strlen(argv[0]);
    snprintf(path, sizeof(path),
             strchr(argv[0], '/') || (length > 3 && !strcmp(argv[0] + length - 3, ".ko"))
                 ? "%s" : "/lib/modules/%s.ko", argv[0]);
    for (int i = 1; i < count; i++) {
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
        cu_perror("insmod", argv[0]);
    close(fd);
    return rc < 0;
}
