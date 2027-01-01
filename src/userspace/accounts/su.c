/*
 * su.c - become another user: su [-l] [-c command] [-s shell] [-] [user [argument...]]
 *
 *   -   (or -l) as with a login: another environment, and in the directory of the user
 *   -c  run this command, and not a shell to type at
 *   -s  another shell than that of the user
 *
 * Without a user it is root. Everybody but root has to know the password.
 */
#include "account.h"
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *command = NULL, *shell = NULL, *name = "root";
    bool login = false;
    struct passwd *user;
    char **arguments;
    int opt;

    while ((opt = getopt(argc, argv, "+lc:s:")) != -1) {
        switch (opt) {
        case 'l': login = true; break;
        case 'c': command = optarg; break;
        case 's': shell = optarg; break;
        default:
            fprintf(stderr, "usage: su [-l] [-c command] [-s shell] [-] "
                            "[user [argument...]]\n");
            return 2;
        }
    }
    if (optind < argc && !strcmp(argv[optind], "-")) {
        login = true;
        optind++;
    }
    if (optind < argc)
        name = argv[optind++];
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

    /* -c and the command, then the arguments, which are at the end of argv already. */
    arguments = argv + optind;
    if (command) {
        arguments = calloc((size_t)(argc - optind) + 3, sizeof(*arguments));
        if (!arguments)
            return 1;
        arguments[0] = "-c";
        arguments[1] = (char *)command;
        memcpy(arguments + 2, argv + optind, (size_t)(argc - optind) * sizeof(*arguments));
    }
    if (!shell)
        shell = user->pw_shell;
    account_shell(shell, login, arguments);
    perror(shell);
    return 126;
}
