/*
 * grp.c - reading /etc/group, and the groups of a user.
 */
#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GROUP_FILE "/etc/group"

static FILE *file;
static char line[4096];
static char *members[sizeof(line) / 2];     /* a name and a comma take at least 2 */
static struct group entry;

/* Cut off what is ahead of the next `separator`. Returns what follows, or NULL. */
static char *cut(char *s, char separator)
{
    s = strchr(s, separator);
    if (s)
        *s++ = '\0';
    return s;
}

/* name:password:gid:user,user */
static struct group *parse(void)
{
    char *password, *gid, *users, *end;
    size_t count = 0;

    line[strcspn(line, "\n")] = '\0';
    password = cut(line, ':');
    gid = password ? cut(password, ':') : NULL;
    users = gid ? cut(gid, ':') : NULL;
    if (!users || !*line || *line == '#')
        return NULL;
    entry = (struct group){ .gr_name = line, .gr_passwd = password, .gr_mem = members };
    entry.gr_gid = (gid_t)strtoul(gid, &end, 10);
    if (end == gid || *end)
        return NULL;
    while (users && *users) {
        char *next = cut(users, ',');

        if (*users)
            members[count++] = users;
        users = next;
    }
    members[count] = NULL;
    return &entry;
}

static struct group *read_entry(FILE *from)
{
    while (fgets(line, sizeof(line), from)) {
        struct group *g = parse();

        if (g)
            return g;
    }
    return NULL;
}

struct group *getgrent(void)
{
    if (!file)
        file = fopen(GROUP_FILE, "re");
    return file ? read_entry(file) : NULL;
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

static struct group *find(const char *name, gid_t gid)
{
    FILE *from = fopen(GROUP_FILE, "re");
    struct group *g;

    if (!from)
        return NULL;
    while ((g = read_entry(from)) != NULL)
        if (name ? !strcmp(g->gr_name, name) : g->gr_gid == gid)
            break;
    fclose(from);
    return g;
}

struct group *getgrnam(const char *name)
{
    return find(name, 0);
}

struct group *getgrgid(gid_t gid)
{
    return find(NULL, gid);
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
    while (from && (g = read_entry(from)) != NULL)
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
