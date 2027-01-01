/*
 * useradd.c - add a user: useradd [-M] [-c text] [-d directory] [-g group] [-G group,...]
 *                                 [-s shell] [-u number] name
 *
 *   -c  the full name, or what else there is to say
 *   -d  the home directory, which otherwise is /home/NAME
 *   -g  the group; otherwise a new one with the same name
 *   -G  more groups
 *   -M  do not make the home directory
 *   -s  the shell
 *   -u  the number; otherwise the next one that is free
 *
 * Nobody can log in as the user until there is a password, see passwd.
 */
#include "account.h"
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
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

static bool parse_number(const char *s, unsigned *n)
{
    char *end;

    *n = (unsigned)strtoul(s, &end, 10);
    return *s && !*end;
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

int main(int argc, char **argv)
{
    const char *comment = "", *home = NULL, *group = NULL, *groups = "", *shell = "/bin/sh";
    const char *name, *missing;
    char line[1024], group_line[128], path[PATH_MAX];
    unsigned uid = FIRST_USER_ID, gid;
    bool make_home = true, has_uid = false;
    int opt;

    while ((opt = getopt(argc, argv, "Mc:d:g:G:s:u:")) != -1) {
        switch (opt) {
        case 'M': make_home = false; break;
        case 'c': comment = optarg; break;
        case 'd': home = optarg; break;
        case 'g': group = optarg; break;
        case 'G': groups = optarg; break;
        case 's': shell = optarg; break;
        case 'u':
            if (!parse_number(optarg, &uid))
                return fail(optarg, "is not a number");
            has_uid = true;
            break;
        default: optind = argc;
        }
    }
    if (optind + 1 != argc) {
        fprintf(stderr, "usage: useradd [-M] [-c text] [-d directory] [-g group] "
                        "[-G group,...] [-s shell] [-u number] name\n");
        return 2;
    }
    name = argv[optind];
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

    if (make_home) {
        if (mkdir(home, 0700) < 0 && errno != EEXIST)
            return fail(home, strerror(errno));
        if (chown(home, uid, gid) < 0)
            return fail(home, strerror(errno));
    }
    return 0;
}
