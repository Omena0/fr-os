/*
 * chmod.c - change permissions: chmod [-Rv] mode file...
 *
 *   -R  also everything in directories
 *   -v  say what was changed
 *
 * The mode is a number in octal such as 644, or changes such as u+x,go-w. Without u, g, o or a
 * ahead of it, a change is for all, but leaves out what the umask has.
 */
#include "util.h"
#include <ftw.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *wanted;
static mode_t mask;
static bool verbose;
static int status;

static void change(const char *path, const struct stat *st)
{
    mode_t mode;
    char text[11];

    cu_parse_mode(wanted, st->st_mode, S_ISDIR(st->st_mode), mask, &mode);
    if (chmod(path, mode) < 0) {
        cu_perror("chmod", path);
        status = 1;
    } else if (verbose && mode != (st->st_mode & 07777)) {
        cu_format_mode(mode, text);
        printf("%s: %04o (%s)\n", path, mode, text + 1);
    }
}

static int visit(const char *path, const struct stat *st, int type, struct FTW *where)
{
    (void)where;
    if (type == FTW_NS || type == FTW_DNR) {
        cu_perror("chmod", path);
        status = 1;
    }
    /* A link has no permissions, and what it leads to may be anywhere. */
    if (type != FTW_NS && type != FTW_SL)
        change(path, st);
    return 0;
}

int main(int argc, char **argv)
{
    bool recursive = false;
    mode_t unused;
    int i = 1;

    /* Not with getopt(): -w and -x are modes. */
    for (; i < argc && argv[i][0] == '-' && argv[i][1] &&
           argv[i][1 + strspn(argv[i] + 1, "Rv")] == '\0'; i++) {
        recursive |= strchr(argv[i], 'R') != NULL;
        verbose |= strchr(argv[i], 'v') != NULL;
    }
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (argc - i < 2) {
        fprintf(stderr, "usage: chmod [-Rv] mode file...\n");
        return 1;
    }
    wanted = argv[i++];
    mask = umask(0);
    umask(mask);
    if (!cu_parse_mode(wanted, 0, false, mask, &unused)) {
        fprintf(stderr, "chmod: %s: this is not a mode\n", wanted);
        return 1;
    }
    for (; i < argc; i++) {
        struct stat st;

        if (recursive ? nftw(argv[i], visit, 16, FTW_PHYS) < 0 : stat(argv[i], &st) < 0) {
            cu_perror("chmod", argv[i]);
            status = 1;
        } else if (!recursive) {
            change(argv[i], &st);
        }
    }
    return status;
}
