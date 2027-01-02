/*
 * grp.c - reading /etc/group, and the groups of a user.
 */
#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GROUP_FILE "/etc/group"

static FILE *file;
static char line[8192];
static struct group entry;

/* Cut off what is ahead of the next `separator`. Returns what follows, or NULL. */
static char *cut(char *s, char separator)
{
    s = strchr(s, separator);
    if (s)
        *s++ = '\0';
    return s;
}

/* name:password:gid:user,user. The list of users goes behind the text. */
static bool parse(char *text, size_t size, struct group *to, int *error)
{
    char *password, *gid, *users, *end, **members;
    size_t length = strcspn(text, "\n"), start, room, count = 0;

    text[length] = '\0';
    password = cut(text, ':');
    gid = password ? cut(password, ':') : NULL;
    users = gid ? cut(gid, ':') : NULL;
    if (!users || !*text || *text == '#')
        return false;
    *to = (struct group){ .gr_name = text, .gr_passwd = password };
    to->gr_gid = (gid_t)strtoul(gid, &end, 10);
    if (end == gid || *end)
        return false;
    start = length + 1 + -((uintptr_t)text + length + 1) % sizeof(char *);
    room = start < size ? (size - start) / sizeof(char *) : 0;
    members = (char **)(text + start);
    while (users && *users && count < room) {
        char *next = cut(users, ',');

        if (*users)
            members[count++] = users;
        users = next;
    }
    if (count >= room) {
        *error = ERANGE;
        return false;
    }
    members[count] = NULL;
    to->gr_mem = members;
    return true;
}

/* The next one. False at the end, and *error if it does not fit. */
static bool read_entry(FILE *from, struct group *to, char *text, size_t size, int *error)
{
    while (!*error && fgets(text, (int)size, from)) {
        if (!strchr(text, '\n') && !feof(from))
            *error = ERANGE;
        else if (parse(text, size, to, error))
            return true;
    }
    return false;
}

static struct group *next_entry(FILE *from)
{
    int error = 0;

    return read_entry(from, &entry, line, sizeof(line), &error) ? &entry : NULL;
}

struct group *getgrent(void)
{
    if (!file)
        file = fopen(GROUP_FILE, "re");
    return file ? next_entry(file) : NULL;
}

void endgrent(void)
{
    if (file)
        fclose(file);
    file = NULL;
}

void setgrent(void)
{
    endgrent();
}

/* Returns an error number. That there is no such group is none. */
static int find(const char *name, gid_t gid, struct group *to, char *text, size_t size,
                struct group **result)
{
    FILE *from = fopen(GROUP_FILE, "re");
    int error = 0;

    *result = NULL;
    if (!from)
        return errno;
    while (!*result && read_entry(from, to, text, size, &error))
        if (name ? !strcmp(to->gr_name, name) : to->gr_gid == gid)
            *result = to;
    fclose(from);
    return error;
}

int getgrnam_r(const char *name, struct group *to, char *text, size_t size,
               struct group **result)
{
    return find(name, 0, to, text, size, result);
}

int getgrgid_r(gid_t gid, struct group *to, char *text, size_t size, struct group **result)
{
    return find(NULL, gid, to, text, size, result);
}

struct group *getgrnam(const char *name)
{
    struct group *g;

    find(name, 0, &entry, line, sizeof(line), &g);
    return g;
}

struct group *getgrgid(gid_t gid)
{
    struct group *g;

    find(NULL, gid, &entry, line, sizeof(line), &g);
    return g;
}

static bool has_member(const struct group *g, const char *user)
{
    for (char **member = g->gr_mem; *member; member++)
        if (!strcmp(*member, user))
            return true;
    return false;
}

int getgrouplist(const char *user, gid_t group, gid_t *list, int *count)
{
    FILE *from = fopen(GROUP_FILE, "re");
    int room = *count, found = 0;
    struct group *g;

    if (found++ < room)
        list[0] = group;
    while (from && (g = next_entry(from)) != NULL)
        if (g->gr_gid != group && has_member(g, user) && found++ < room)
            list[found - 1] = g->gr_gid;
    if (from)
        fclose(from);
    *count = found;
    return found <= room ? found : -1;
}

int initgroups(const char *user, gid_t group)
{
    gid_t list[NGROUPS_MAX];
    int count = NGROUPS_MAX;

    if (getgrouplist(user, group, list, &count) < 0)
        count = NGROUPS_MAX;        /* as on other systems, the rest is left out */
    return setgroups((size_t)count, list);
}
