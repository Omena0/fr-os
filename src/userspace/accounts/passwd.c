/*
 * passwd.c - change a password.
 *
 * Only root can use the options, or change that of somebody else.
 */
#include "account.h"
#include <crypt.h>
#include <args.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LENGTH_MIN 4

/* Returns the hash of a new password, or NULL. */
static const char *ask_new(void)
{
    char first[512], *again;
    const char *typed = getpass("New password: ");
    bool same;

    if (!typed)
        return NULL;
    snprintf(first, sizeof(first), "%s", typed);
    if (strlen(first) < LENGTH_MIN && getuid() != 0) {
        fprintf(stderr, "passwd: it needs at least %d characters\n", LENGTH_MIN);
        return NULL;
    }
    again = getpass("Again: ");
    same = again && !strcmp(first, again);
    if (again)
        memset(again, 0, strlen(again));
    if (!same) {
        fprintf(stderr, "passwd: they are not the same\n");
        return NULL;
    }
    again = crypt(first, crypt_gensalt(NULL, 0, NULL, 0));
    memset(first, 0, sizeof(first));
    return again;
}

static const char *changed_lock(const char *name, bool lock)
{
    static char hash[256];
    const struct spwd *shadow = getspnam(name);
    const char *old = shadow ? shadow->sp_pwdp : "*";

    if (!lock && !strcmp(old, "!")) {
        fprintf(stderr, "passwd: there is no password to unlock. Set one\n");
        return NULL;
    }
    old += strspn(old, "!");
    snprintf(hash, sizeof(hash), "%s%s", lock ? "!" : "", old);
    return hash;
}

enum { CHANGE, DELETE, LOCK, UNLOCK };

static int action = CHANGE;

static const struct arg_option options[] = {
    ARG_CHOICE('d', "delete", &action, DELETE, "take it away, so that everybody can log in"),
    ARG_CHOICE('l', "lock", &action, LOCK, "lock it, so that nobody can"),
    ARG_CHOICE('u', "unlock", &action, UNLOCK, "unlock it"),
    ARG_END
};

static const struct arg_program program = {
    .name = "passwd", .operands = "[user]",
    .summary = "Change the password of a user, or your own.",
    .options = options, .max = 1,
};

int main(int argc, char **argv)
{
    const struct passwd *me = getpwuid(getuid());
    char *own = me ? strdup(me->pw_name) : NULL;
    const char *name, *hash;
    struct passwd *user;
    int count = args_parse(&program, argc, &argv);

    name = count ? argv[0] : own;
    user = name ? account_find(name) : NULL;
    if (!user) {
        fprintf(stderr, "passwd: there is no such user\n");
        return 1;
    }
    if (getuid() != 0 && (action != CHANGE || user->pw_uid != getuid())) {
        fprintf(stderr, "passwd: only root can do that\n");
        return 1;
    }

    if (action == DELETE) {
        hash = "";
    } else if (action != CHANGE) {
        hash = changed_lock(name, action == LOCK);
    } else {
        printf("The password of %s\n", name);
        fflush(stdout);
        if (getuid() != 0 && !account_authenticate(user, "Current password: ")) {
            fprintf(stderr, "passwd: that is not the password\n");
            return 1;
        }
        hash = ask_new();
    }
    if (!hash)
        return 1;
    if (!account_set_hash(name, hash)) {
        perror("passwd: " SHADOW_FILE);
        return 1;
    }
    puts("Changed.");
    return 0;
}
