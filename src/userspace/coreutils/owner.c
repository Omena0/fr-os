/*
 * owner.c - what chown and chgrp do.
 */
#include "util.h"
#include <ftw.h>
#include <getopt.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *program;
static uid_t user = (uid_t)-1;
static gid_t group = (gid_t)-1;
static bool link_itself;
static int status;

static void failed(const char *path)
{
    cu_perror(program, path);
    status = 1;
}

static int visit(const char *path, const struct stat *st, int type, struct FTW *where)
{
    (void)st, (void)where;
    if (type == FTW_NS || type == FTW_DNR)
        failed(path);
    if (type != FTW_NS && lchown(path, user, group) < 0)
        failed(path);
    return 0;
}

static bool parse_number(const char *text, unsigned *id)
{
    char *end;

    *id = (unsigned)strtoul(text, &end, 10);
    return *text && !*end;
}

static bool parse_group(char *text)
{
    const struct group *g = getgrnam(text);

    if (g)
        group = g->gr_gid;
    return g || parse_number(text, &group);
}

/* user, user:group, :group, or user: for the group of this user. */
static bool parse_owner(char *text)
{
    char *colon = strchr(text, ':');
    const struct passwd *p;

    if (colon)
        *colon++ = '\0';
    if (*text) {
        p = getpwnam(text);
        if (p)
            user = p->pw_uid;
        else if (!parse_number(text, &user))
            return false;
        if (colon && !*colon) {
            if (!p)
                return false;
            group = p->pw_gid;
        }
    }
    return !colon || !*colon || parse_group(colon);
}

int cu_change_owner(const char *name, bool only_group, int argc, char **argv)
{
    bool recursive = false;
    int opt;

    program = name;
    while ((opt = getopt(argc, argv, "Rh")) != -1) {
        recursive |= opt == 'R';
        link_itself |= opt == 'h';
        if (opt == '?')
            optind = argc;
    }
    if (argc - optind < 2) {
        fprintf(stderr, "usage: %s [-R] [-h] %s file...\n", name,
                only_group ? "group" : "[user][:group]");
        return 2;
    }
    if (!(only_group ? parse_group : parse_owner)(argv[optind])) {
        fprintf(stderr, "%s: %s: nobody has this name\n", name, argv[optind]);
        return 2;
    }
    for (int i = optind + 1; i < argc; i++) {
        if (recursive ? nftw(argv[i], visit, 16, FTW_PHYS) < 0
                      : (link_itself ? lchown : chown)(argv[i], user, group) < 0)
            failed(argv[i]);
    }
    return status;
}
