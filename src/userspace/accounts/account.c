/*
 * account.c - what the programs about users share. See account.h.
 */
#include "account.h"
#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PATH    "/bin:/usr/bin"
#define SECONDS_PER_DAY 86400
#define WRONG_DELAY     2       /* seconds, so that nobody can try many */

struct passwd *account_find(const char *name)
{
    const struct passwd *found = getpwnam(name);
    struct passwd *copy = found ? malloc(sizeof(*copy)) : NULL;

    if (!copy)
        return NULL;
    *copy = *found;
    copy->pw_name = strdup(found->pw_name);
    copy->pw_passwd = strdup(found->pw_passwd);
    copy->pw_gecos = strdup(found->pw_gecos);
    copy->pw_dir = strdup(found->pw_dir);
    copy->pw_shell = strdup(*found->pw_shell ? found->pw_shell : "/bin/sh");
    return copy;
}

/* An x in /etc/passwd says that the hash is in /etc/shadow. */
static const char *hash_of(const struct passwd *user)
{
    const struct spwd *shadow;

    if (strcmp(user->pw_passwd, "x"))
        return user->pw_passwd;
    shadow = getspnam(user->pw_name);
    return shadow ? shadow->sp_pwdp : "*";
}

bool account_authenticate(const struct passwd *user, const char *prompt)
{
    const char *hash = user ? hash_of(user) : "*", *result;
    char *password;
    bool right;

    if (!*hash)
        return true;
    /* Ask also if nothing can be right, so that one cannot tell which users there are. */
    password = getpass(prompt);
    if (!password)
        return false;
    result = crypt(password, *hash == '$' ? hash : "$6$nobody$");
    right = *hash == '$' && result && !strcmp(result, hash);
    memset(password, 0, strlen(password));
    if (!right)
        sleep(WRONG_DELAY);
    return right;
}

bool account_become(const struct passwd *user)
{
    return initgroups(user->pw_name, user->pw_gid) == 0 && setgid(user->pw_gid) == 0 &&
           setuid(user->pw_uid) == 0;
}

void account_environment(const struct passwd *user, bool clean)
{
    if (clean) {
        const char *term = getenv("TERM");
        char *kept = term ? strdup(term) : NULL;

        clearenv();
        if (kept)
            setenv("TERM", kept, 1);
    }
    setenv("HOME", user->pw_dir, 1);
    setenv("USER", user->pw_name, 1);
    setenv("LOGNAME", user->pw_name, 1);
    setenv("SHELL", user->pw_shell, 1);
    setenv("PATH", DEFAULT_PATH, clean);
}

void account_shell(const char *path, bool login, char *const *arguments)
{
    const char *slash = strrchr(path, '/');
    char name[NAME_MAX + 2], **argv;
    size_t count = 0;

    while (arguments && arguments[count])
        count++;
    argv = calloc(count + 2, sizeof(*argv));
    if (!argv)
        return;
    snprintf(name, sizeof(name), "%s%s", login ? "-" : "", slash ? slash + 1 : path);
    argv[0] = name;
    for (size_t i = 0; i < count; i++)
        argv[i + 1] = arguments[i];
    execv(path, argv);
    free(argv);
}

/* ---------------------------------------------------------------- files ----- */

bool account_line_is(const char *line, const char *name)
{
    size_t length = strlen(name);

    return !strncmp(line, name, length) && line[length] == ':';
}

static bool copy_edited(FILE *from, FILE *to, account_edit_fn edit, void *context)
{
    char *line = NULL;
    size_t room = 0;
    bool ok = true;

    errno = 0;
    while (ok && getline(&line, &room, from) >= 0) {
        char *new;

        line[strcspn(line, "\n")] = '\0';
        new = edit ? edit(line, context) : strdup(line);
        if (new)
            ok = fprintf(to, "%s\n", new) >= 0;
        else if (!edit)
            ok = false;
        free(new);
    }
    free(line);
    return ok && !ferror(from);
}

/* The new contents get the name with a + first. As that name must not exist yet, two programs
 * cannot change the file at the same time. */
bool account_edit(const char *file, mode_t mode, account_edit_fn edit, void *context,
                  const char *added)
{
    char temporary[PATH_MAX];
    FILE *from, *to = NULL;
    bool ok = false;
    int fd;

    snprintf(temporary, sizeof(temporary), "%s+", file);
    fd = open(temporary, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno == EEXIST)
            fprintf(stderr, "%s exists: another program is changing the file, or was stopped "
                            "while it did\n", temporary);
        return false;
    }
    from = fopen(file, "re");
    if (from || errno == ENOENT)
        to = fdopen(fd, "w");
    if (to) {
        ok = !from || copy_edited(from, to, edit, context);
        if (ok && added)
            ok = fprintf(to, "%s\n", added) >= 0;
        ok = ok && fflush(to) == 0 && fchmod(fd, mode) == 0 && fsync(fd) == 0;
        ok = fclose(to) == 0 && ok;
    } else {
        close(fd);
    }
    if (from)
        fclose(from);
    ok = ok && rename(temporary, file) == 0;
    if (ok) {
        sync();                 /* the new name too */
    } else {
        int error = errno;

        unlink(temporary);
        errno = error;
    }
    return ok;
}

static char *leave_out(const char *line, void *name)
{
    return account_line_is(line, name) ? NULL : strdup(line);
}

bool account_set_hash(const char *name, const char *hash)
{
    char line[512];

    snprintf(line, sizeof(line), "%s:%s:%ld:0:99999:7:::", name, hash,
             (long)(time(NULL) / SECONDS_PER_DAY));
    return account_edit(SHADOW_FILE, 0600, leave_out, (void *)name, line);
}
