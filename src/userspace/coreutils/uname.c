/*
 * uname.c - what system this is.
 */
#include "util.h"
#include <args.h>
#include <sys/utsname.h>

enum { SYSTEM, NODE, RELEASE, VERSION, MACHINE, PARTS };

static bool all, wanted[PARTS];

static const struct arg_option options[] = {
    ARG_FLAG('a', "all", &all, "everything"),
    ARG_FLAG('s', "kernel-name", &wanted[SYSTEM], "the name of the system, as without options"),
    ARG_FLAG('n', "nodename", &wanted[NODE], "the name of this machine"),
    ARG_FLAG('r', "kernel-release", &wanted[RELEASE], "the version of the kernel"),
    ARG_FLAG('v', "kernel-version", &wanted[VERSION], "when it was built"),
    ARG_FLAG('m', "machine", &wanted[MACHINE], "the kind of processor"),
    ARG_END
};

static const struct arg_program program = {
    .name = "uname", .summary = "Print what system this is.", .options = options, .max = -1,
    .failure = 1,
};

int main(int argc, char **argv)
{
    bool any = false, printed = false;
    struct utsname u;

    args_parse(&program, argc, &argv);
    if (uname(&u) < 0) {
        cu_perror("uname", NULL);
        return 1;
    }
    const char *const parts[PARTS] = { u.sysname, u.nodename, u.release, u.version, u.machine };

    for (int i = 0; i < PARTS; i++)
        any |= wanted[i];
    for (int i = 0; i < PARTS; i++) {
        if (!all && !wanted[i] && (any || i != SYSTEM))
            continue;
        printf("%s%s", printed ? " " : "", parts[i]);
        printed = true;
    }
    putchar('\n');
    return cu_finish("uname", 0, 1);
}
