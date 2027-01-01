/*
 * pwd.c - reading /etc/passwd.
 */
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PASSWD_FILE "/etc/passwd"
#define FIELDS 7

static FILE *file;
static char line[1024];
static struct passwd entry;

/* name:password:uid:gid:full name:home:shell */
static struct passwd *parse(void)
{
    char *fields[FIELDS], *s = line;

    line[strcspn(line, "\n")] = '\0';
    for (int i = 0; i < FIELDS; i++) {
        if (!s)
            return NULL;
        fields[i] = s;
        s = strchr(s, ':');
        if (s)
            *s++ = '\0';
    }
    if (!*fields[0] || *fields[0] == '#')
        return NULL;
    entry = (struct passwd){
        .pw_name = fields[0], .pw_passwd = fields[1],
        .pw_uid = (uid_t)strtoul(fields[2], NULL, 10),
        .pw_gid = (gid_t)strtoul(fields[3], NULL, 10),
        .pw_gecos = fields[4], .pw_dir = fields[5], .pw_shell = fields[6],
    };
    return &entry;
}

static struct passwd *read_entry(FILE *from)
{
    while (fgets(line, sizeof(line), from)) {
        struct passwd *p = parse();

        if (p)
            return p;
    }
    return NULL;
}

struct passwd *getpwent(void)
{
    if (!file)
        file = fopen(PASSWD_FILE, "re");
    return file ? read_entry(file) : NULL;
}

void endpwent(void)
{
    if (file)
        fclose(file);
    file = NULL;
}

void setpwent(void)
{
    endpwent();
}

static struct passwd *find(const char *name, uid_t uid)
{
    FILE *from = fopen(PASSWD_FILE, "re");
    struct passwd *p = NULL;

    if (!from)
        return NULL;
    while ((p = read_entry(from)) != NULL)
        if (name ? !strcmp(p->pw_name, name) : p->pw_uid == uid)
            break;
    fclose(from);
    return p;
}

struct passwd *getpwnam(const char *name)
{
    return find(name, 0);
}

struct passwd *getpwuid(uid_t uid)
{
    return find(NULL, uid);
}
