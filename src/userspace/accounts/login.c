/*
 * login.c - start a session for a user.
 *
 * Init runs it on the console. The shell takes its place, so init sees the session end.
 */
#include "account.h"
#include <errno.h>
#include <args.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#define ATTEMPTS 5

static const int signals[] = { SIGINT, SIGQUIT, SIGTSTP };

static void handle_signals(void (*how)(int))
{
    for (size_t i = 0; i < sizeof(signals) / sizeof(*signals); i++)
        signal(signals[i], how);
}

/* Returns what was typed without the blanks around it, or NULL at the end of the input. */
static char *ask_name(void)
{
    static char line[256];
    struct utsname system;
    char *name = line;

    uname(&system);
    do {
        printf("%s login: ", system.nodename);
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin))
            return NULL;
        name = line + strspn(line, " \t");
        name[strcspn(name, " \t\n")] = '\0';
    } while (!*name);
    return name;
}

static struct passwd *authenticate(const char *name)
{
    for (int i = 0; i < ATTEMPTS; i++) {
        struct passwd *user;

        if (!name && !(name = ask_name()))
            return NULL;
        user = account_find(name);
        if (account_authenticate(user, "Password: ") && user)
            return user;
        puts("Login incorrect\n");
        name = NULL;
    }
    return NULL;
}

/* Others cannot read what is typed, but can send messages if they are in the group. */
static void take_terminal(const struct passwd *user)
{
    const char *tty = ttyname(STDIN_FILENO);

    if (tty && (chown(tty, user->pw_uid, TTY_GROUP) < 0 || chmod(tty, 0620) < 0))
        perror(tty);
}

static void go_home(struct passwd *user)
{
    if (chdir(user->pw_dir) == 0)
        return;
    printf("%s: %s. The session starts in /\n", user->pw_dir, strerror(errno));
    user->pw_dir = "/";
    chdir("/");
}

static bool keep_environment, trusted;

static const struct arg_option options[] = {
    ARG_FLAG('p', NULL, &keep_environment, "keep the environment"),
    ARG_FLAG('f', NULL, &trusted, "do not ask for the password"),
    ARG_END
};

static const struct arg_program program = {
    .name = "login", .operands = "[user]",
    .summary = "Start a session for a user.",
    .options = options, .max = 1,
};

int main(int argc, char **argv)
{
    struct passwd *user;
    int count = args_parse(&program, argc, &argv);

    if (geteuid() != 0) {
        fprintf(stderr, "login: only root can start a session. Try su\n");
        return 1;
    }
    handle_signals(SIG_IGN);
    user = trusted && count ? account_find(argv[0]) : authenticate(argv[0]);
    if (!user) {
        if (trusted)
            fprintf(stderr, "login: there is no such user\n");
        return 1;
    }

    take_terminal(user);
    if (!account_become(user)) {
        perror("login");
        return 1;
    }
    go_home(user);
    account_environment(user, !keep_environment);
    handle_signals(SIG_DFL);
    fflush(stdout);
    account_shell(user->pw_shell, true, NULL);
    perror(user->pw_shell);
    return 1;
}
