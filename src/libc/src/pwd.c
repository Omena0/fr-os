/*
 * pwd.c - reading /etc/passwd.
 */
#include <errno.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PASSWD_FILE "/etc/passwd"
#define FIELDS 7

static FILE *file;
static char line[1024];
static struct passwd entry;

static bool parse_id(const char *text, unsigned *id)
{
    char *end;

    *id = (unsigned)strtoul(text, &end, 10);
    return end != text && !*end;
}

/* name:password:uid:gid:full name:home:shell */
static bool parse(char *s, struct passwd *to)
{
    char *fields[FIELDS];
    unsigned uid, gid;

    s[strcspn(s, "\n")] = '\0';
    for (int i = 0; i < FIELDS; i++) {
        if (!s)
            return false;
        fields[i] = s;
        s = strchr(s, ':');
        if (s)
            *s++ = '\0';
    }
    /* An id that is no number must not become 0, which is root. */
    if (!*fields[0] || *fields[0] == '#' || !parse_id(fields[2], &uid) ||
        !parse_id(fields[3], &gid))
        return false;
    *to = (struct passwd){
        .pw_name = fields[0], .pw_passwd = fields[1],
        .pw_uid = uid, .pw_gid = gid,
        .pw_gecos = fields[4], .pw_dir = fields[5], .pw_shell = fields[6],
    };
    return true;
}

/* The next one, with its text in `text`. False at the end, and *error if it does not fit. */
static bool read_entry(FILE *from, struct passwd *to, char *text, size_t size, int *error)
{
    while (fgets(text, (int)size, from)) {
        if (!strchr(text, '\n') && !feof(from)) {
            *error = ERANGE;
            return false;
        }
        if (parse(text, to))
            return true;
    }
    return false;
}

struct passwd *getpwent(void)
{
    int error;

    if (!file)
        file = fopen(PASSWD_FILE, "re");
    return file && read_entry(file, &entry, line, sizeof(line), &error) ? &entry : NULL;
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

/* Returns an error number. That there is no such user is none. */
static int find(const char *name, uid_t uid, struct passwd *to, char *text, size_t size,
                struct passwd **result)
{
    FILE *from = fopen(PASSWD_FILE, "re");
    int error = 0;

    *result = NULL;
    if (!from)
        return errno;
    while (!*result && read_entry(from, to, text, size, &error))
        if (name ? !strcmp(to->pw_name, name) : to->pw_uid == uid)
            *result = to;
    fclose(from);
    return error;
}

int getpwnam_r(const char *name, struct passwd *to, char *text, size_t size,
               struct passwd **result)
{
    return find(name, 0, to, text, size, result);
}

int getpwuid_r(uid_t uid, struct passwd *to, char *text, size_t size, struct passwd **result)
{
    return find(NULL, uid, to, text, size, result);
}

struct passwd *getpwnam(const char *name)
{
    struct passwd *p;

    find(name, 0, &entry, line, sizeof(line), &p);
    return p;
}

struct passwd *getpwuid(uid_t uid)
{
    struct passwd *p;

    find(NULL, uid, &entry, line, sizeof(line), &p);
    return p;
}
