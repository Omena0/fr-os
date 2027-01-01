/*
 * mkdir.c - make directories.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

static bool parents, verbose;
static const char *mode_text;
static mode_t mode = 0777;

static const struct arg_option options[] = {
    ARG_FLAG('p', "parents", &parents, "also those that it is in. One that exists is no error"),
    ARG_STRING('m', "mode", &mode_text, "MODE", "permissions as for chmod, whatever the umask"),
    ARG_FLAG('v', "verbose", &verbose, "say what is made"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mkdir", .operands = "directory...", .summary = "Make directories.",
    .options = options, .min = 1, .failure = 1,
};

static bool make(const char *path, bool is_last)
{
    struct stat st;

    if (mkdir(path, is_last ? mode : 0777) < 0) {
        int error = errno;

        /* On a read-only filesystem it is another error even if the directory is there. */
        if (parents && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
            return true;
        errno = error;
        cu_perror("mkdir", path);
        return false;
    }
    if (verbose)
        printf("mkdir: made '%s'\n", path);
    if (is_last && mode_text && chmod(path, mode) < 0) {
        cu_perror("mkdir", path);
        return false;
    }
    return true;
}

static bool make_all(char *path)
{
    for (char *s = path + strspn(path, "/"); parents && (s = strchr(s, '/')) != NULL;) {
        bool ok, at_end = !s[strspn(s, "/")];

        if (at_end)
            break;
        *s = '\0';
        ok = make(path, false);
        *s = '/';
        if (!ok)
            return false;
        s += strspn(s, "/");
    }
    return make(path, true);
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    if (mode_text && !cu_parse_mode(mode_text, 0777, true, 0, &mode))
        args_fail(&program, "%s is not a mode", mode_text);
    for (int i = 0; i < count; i++)
        ok &= make_all(argv[i]);
    return cu_finish("mkdir", !ok, 1);
}
