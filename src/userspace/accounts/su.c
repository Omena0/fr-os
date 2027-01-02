/*
 * su.c - become another user.
 *
 * Everybody but root has to know the password.
 */
#include "account.h"
#include <args.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *command, *shell;
static bool login;

static const struct arg_option options[] = {
    ARG_FLAG('l', "login", &login,
             "as with a login, which - is too: another environment, in the home directory"),
    ARG_STRING('c', "command", &command, "COMMAND", "run this, and not a shell to type at"),
    ARG_STRING('s', "shell", &shell, "FILE", "another shell than that of the user"),
    ARG_END
};

static const struct arg_program program = {
    .name = "su", .operands = "[-] [user [argument...]]",
    .summary = "Become another user, or root without one. The arguments are for the shell.",
    .options = options, .command = true,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *name = "root";
    struct passwd *user;
    char **arguments;

    if (count && !strcmp(argv[0], "-")) {
        login = true;
        argv++;
        count--;
    }
    if (count) {
        name = *argv++;
        count--;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "su: needs the set-user-ID bit, and to belong to root\n");
        return 1;
    }

    user = account_find(name);
    if (!user && getuid() == 0) {
        fprintf(stderr, "su: %s: there is no such user\n", name);
        return 1;
    }
    if (getuid() != 0 && (!account_authenticate(user, "Password: ") || !user)) {
        fprintf(stderr, "su: incorrect password\n");
        return 1;
    }
    if (!account_become(user)) {
        perror("su");
        return 1;
    }
    account_environment(user, login);
    if (login && chdir(user->pw_dir) < 0) {
        perror(user->pw_dir);
        chdir("/");
    }

    /* -c and the command, then the arguments, which are what is left of argv. */
    arguments = argv;
    if (command) {
        arguments = calloc((size_t)count + 3, sizeof(*arguments));
        if (!arguments)
            return 1;
        arguments[0] = "-c";
        arguments[1] = (char *)command;
        memcpy(arguments + 2, argv, (size_t)count * sizeof(*arguments));
    }
    if (!shell)
        shell = user->pw_shell;
    account_shell(shell, login, arguments);
    perror(shell);
    return 126;
}
