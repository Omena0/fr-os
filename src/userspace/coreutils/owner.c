/*
 * owner.c - what chown and chgrp do.
 */
#include "util.h"
#include <ftw.h>
#include <args.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *program;
static uid_t user = (uid_t)-1;
static gid_t group = (gid_t)-1;
static bool recursive, link_itself;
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
    const struct arg_option options[] = {
        ARG_FLAG('R', "recursive", &recursive, "also everything in directories"),
        ARG_FLAG('h', "no-dereference", &link_itself, "a link itself, and not what it leads to"),
        ARG_END
    };
    const struct arg_program arguments = {
        .name = name, .operands = only_group ? "group file..." : "[user][:group] file...",
        .summary = only_group ? "Give files to another group." : "Give files to another user.",
        .options = options, .min = 2, .failure = 1,
    };
    int count = args_parse(&arguments, argc, &argv);

    program = name;
    if (!(only_group ? parse_group : parse_owner)(argv[0])) {
        fprintf(stderr, "%s: %s: nobody has this name\n", name, argv[0]);
        return 2;
    }
    for (int i = 1; i < count; i++) {
        if (recursive ? nftw(argv[i], visit, 16, FTW_PHYS) < 0
                      : (link_itself ? lchown : chown)(argv[i], user, group) < 0)
            failed(argv[i]);
    }
    return status;
}
