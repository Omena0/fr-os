/*
 * userdel.c - remove a user: userdel [-r] name
 *
 *   -r  also the home directory with everything in it
 *
 * The group with the name of the user goes too, if nobody else is in it.
 */
#include "account.h"
#include <errno.h>
#include <ftw.h>
#include <getopt.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct removal {
    const char *name;
    bool group_in_use;
};

static char *without_user(const char *line, void *context)
{
    const struct removal *r = context;

    return account_line_is(line, r->name) ? NULL : strdup(line);
}

/* The group, without the user among its members. */
static char *without_member(const char *line, void *context)
{
    const struct removal *r = context;
    const char *members = strrchr(line, ':');
    char *new, *to;

    if (account_line_is(line, r->name) && !r->group_in_use && members && !members[1])
        return NULL;
    new = strdup(line);
    if (!new || !members)
        return new;
    to = new + (++members - line);
    *to = '\0';
    while (*members) {
        size_t n = strcspn(members, ",");

        if (n != strlen(r->name) || strncmp(members, r->name, n)) {
            if (to[-1] != ':')
                *to++ = ',';
            memcpy(to, members, n);
            to += n;
            *to = '\0';
        }
        members += n + (members[n] == ',');
    }
    return new;
}

static int remove_file(const char *path, const struct stat *st, int type, struct FTW *where)
{
    (void)st, (void)where;
    if ((type == FTW_DP ? rmdir(path) : unlink(path)) < 0)
        perror(path);
    return 0;
}

int main(int argc, char **argv)
{
    bool remove_home = false;
    struct removal r = { 0 };
    const struct passwd *other;
    struct passwd *user;
    int opt;

    while ((opt = getopt(argc, argv, "r")) != -1) {
        remove_home = opt == 'r';
        if (opt != 'r')
            optind = argc;
    }
    if (optind + 1 != argc) {
        fprintf(stderr, "usage: userdel [-r] name\n");
        return 2;
    }
    user = account_find(argv[optind]);
    if (!user) {
        fprintf(stderr, "userdel: %s: there is no such user\n", argv[optind]);
        return 1;
    }
    if (user->pw_uid == 0) {
        fprintf(stderr, "userdel: nothing works without root\n");
        return 1;
    }
    r.name = user->pw_name;
    while ((other = getpwent()) != NULL)
        if (strcmp(other->pw_name, r.name) && other->pw_gid == user->pw_gid)
            r.group_in_use = true;
    endpwent();

    if (!account_edit(PASSWD_FILE, 0644, without_user, &r, NULL) ||
        !account_edit(SHADOW_FILE, 0600, without_user, &r, NULL) ||
        !account_edit(GROUP_FILE, 0644, without_member, &r, NULL)) {
        perror("userdel");
        return 1;
    }
    if (remove_home && strcmp(user->pw_dir, "/") &&
        nftw(user->pw_dir, remove_file, 16, FTW_PHYS | FTW_DEPTH | FTW_MOUNT) < 0 &&
        errno != ENOENT)
        perror(user->pw_dir);
    return 0;
}
