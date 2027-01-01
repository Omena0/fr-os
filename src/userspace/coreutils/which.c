/*
 * which.c - where the shell finds a program.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool all;

static const struct arg_option options[] = {
    ARG_FLAG('a', "all", &all, "all of them, and not only the first one"),
    ARG_END
};

static const struct arg_program program = {
    .name = "which", .operands = "program...",
    .summary = "Print where the shell finds a program.", .options = options, .min = 1,
};

static bool is_program(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && eaccess(path, X_OK) == 0;
}

static bool find(const char *name)
{
    const char *path = getenv("PATH");
    char *list, *rest, *dir;
    bool found = false;

    if (strchr(name, '/')) {
        found = is_program(name);
        if (found)
            puts(name);
        return found;
    }
    list = rest = cu_copy_string(path ? path : "/bin");
    while ((all || !found) && (dir = strsep(&rest, ":")) != NULL) {
        char *full = cu_join(*dir ? dir : ".", name);

        if (is_program(full)) {
            puts(full);
            found = true;
        }
        free(full);
    }
    free(list);
    return found;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    for (int i = 0; i < count; i++)
        ok &= find(argv[i]);
    return cu_finish("which", !ok, 1);
}
