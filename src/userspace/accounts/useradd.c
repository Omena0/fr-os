/*
 * useradd.c - add a user.
 *
 * The number is the next one that is free, and the group a new one with the same name.
 */
#include "account.h"
#include <ctype.h>
#include <errno.h>
#include <args.h>
#include <grp.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail(const char *what, const char *why)
{
    fprintf(stderr, "useradd: %s: %s\n", what, why);
    return 1;
}

static bool is_name(const char *s)
{
    if (!islower((unsigned char)*s) && *s != '_')
        return false;
    for (const char *c = s; *c; c++)
        if (!islower((unsigned char)*c) && !isdigit((unsigned char)*c) && *c != '_' && *c != '-')
            return false;
    return strlen(s) <= 32;
}

static bool is_free(unsigned id)
{
    return !getpwuid(id) && !getgrgid(id);
}

/* Add the user to the line of each group that is in the list. */
struct membership {
    const char *user;
    const char *groups;         /* separated by commas */
};

static bool in_list(const char *line, const char *list)
{
    size_t length = strcspn(line, ":");

    while (*list) {
        size_t n = strcspn(list, ",");

        if (n == length && !strncmp(line, list, n))
            return true;
        list += n + (list[n] == ',');
    }
    return false;
}

static char *join(const char *line, void *context)
{
    const struct membership *m = context;
    size_t length = strlen(line), size = length + strlen(m->user) + 2;
    char *new;

    if (!in_list(line, m->groups))
        return strdup(line);
    new = malloc(size);
    if (new)
        snprintf(new, size, "%s%s%s", line, length && line[length - 1] != ':' ? "," : "",
                 m->user);
    return new;
}

static const char *missing_group(const char *groups)
{
    static char name[64];

    while (*groups) {
        size_t n = strcspn(groups, ",");

        snprintf(name, sizeof(name), "%.*s", (int)n, groups);
        if (!getgrnam(name))
            return name;
        groups += n + (groups[n] == ',');
    }
    return NULL;
}

static const char *comment = "", *home, *group, *groups = "", *shell = "/bin/sh";
static long number = -1;
static bool no_home;

static const struct arg_option options[] = {
    ARG_STRING('c', "comment", &comment, "TEXT", "the full name, or what else there is to say"),
    ARG_STRING('d', "home-dir", &home, "DIR", "the home directory, and not /home/NAME"),
    ARG_STRING('g', "gid", &group, "GROUP", "this group, and not a new one"),
    ARG_STRING('G', "groups", &groups, "GROUP,...", "more groups"),
    ARG_FLAG('M', "no-create-home", &no_home, "do not make the home directory"),
    ARG_STRING('s', "shell", &shell, "FILE", "the shell"),
    ARG_NUMBER('u', "uid", &number, "N", "the number"),
    ARG_END
};

static const struct arg_program program = {
    .name = "useradd", .operands = "name",
    .summary = "Add a user, with a group and a home directory.",
    .options = options, .min = 1, .max = 1,
};

int main(int argc, char **argv)
{
    const char *name, *missing;
    char line[1024], group_line[128], path[PATH_MAX];
    unsigned uid, gid;
    bool has_uid;

    args_parse(&program, argc, &argv);
    has_uid = number >= 0;
    if (number >= UINT_MAX)
        args_fail(&program, "%ld is too large", number);
    uid = has_uid ? (unsigned)number : FIRST_USER_ID;
    name = argv[0];
    if (!is_name(name))
        return fail(name, "a name has small letters, digits, _ and -, and starts with a letter");
    if (getpwnam(name))
        return fail(name, "exists already");
    if (strpbrk(comment, ":\n") || (home && strpbrk(home, ":\n")) || strpbrk(shell, ":\n"))
        return fail(name, "there cannot be a : in the fields");
    missing = missing_group(groups);
    if (missing)
        return fail(missing, "there is no such group");
    while (!has_uid && !is_free(uid))
        uid++;
    if (getpwuid(uid))
        return fail(name, "somebody else has this number");

    gid = uid;
    if (group) {
        const struct group *g = getgrnam(group);

        if (!g)
            return fail(group, "there is no such group");
        gid = g->gr_gid;
    } else if (getgrnam(name) || getgrgid(gid)) {
        return fail(name, "there is a group with this name or number. Use -g");
    }
    if (!home) {
        snprintf(path, sizeof(path), "/home/%s", name);
        home = path;
    }

    snprintf(group_line, sizeof(group_line), "%s:x:%u:", name, gid);
    snprintf(line, sizeof(line), "%s:x:%u:%u:%s:%s:%s", name, uid, gid, comment, home, shell);
    struct membership m = { name, groups };
    if (!account_edit(GROUP_FILE, 0644, join, &m, group ? NULL : group_line) ||
        !account_set_hash(name, "!") || !account_edit(PASSWD_FILE, 0644, NULL, NULL, line))
        return fail(name, strerror(errno));

    if (!no_home) {
        if (mkdir(home, 0700) < 0 && errno != EEXIST)
            return fail(home, strerror(errno));
        if (chown(home, uid, gid) < 0)
            return fail(home, strerror(errno));
    }
    return 0;
}
