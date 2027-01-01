/* account.h - what the programs about users share. */
#ifndef ACCOUNT_H
#define ACCOUNT_H

#include <pwd.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define PASSWD_FILE "/etc/passwd"
#define GROUP_FILE  "/etc/group"
#define SHADOW_FILE "/etc/shadow"

#define TTY_GROUP       5       /* of terminals, as in filesystem/etc/group */
#define FIRST_USER_ID   1000    /* those below are for the system */

/* A copy that later calls of getpwnam() do not change, or NULL. */
struct passwd *account_find(const char *name);

/* Ask for the password of a user, unless there is none, and say whether it was right. Only
 * root can find out. Takes a while if it was not. */
bool account_authenticate(const struct passwd *user, const char *prompt);

/* Become the user for good. False, with errno, if that does not work. */
bool account_become(const struct passwd *user);

/* HOME, USER, LOGNAME, SHELL and PATH. With `clean`, nothing else is left but TERM. */
void account_environment(const struct passwd *user, bool clean);

/* Run a shell, and only return if that fails. With `login` it is a login shell. `arguments`
 * follow its name, up to NULL. */
void account_shell(const char *path, bool login, char *const *arguments);

/*
 * Change a file with a line for each user or group. `edit` gets each line without its newline,
 * and returns what there should be instead, from malloc(), or NULL to leave the line out.
 * `added` is one more line, or NULL. The file is replaced at once, so nobody sees half of it.
 */
typedef char *(*account_edit_fn)(const char *line, void *context);
bool account_edit(const char *file, mode_t mode, account_edit_fn edit, void *context,
                  const char *added);

/* Whether the line is the one of this user or group. */
bool account_line_is(const char *line, const char *name);

/* Store the hash of a password, or what else is in its place. */
bool account_set_hash(const char *name, const char *hash);

#endif /* ACCOUNT_H */
