/*
 * init.c - Fr Init, the first process.
 *
 * It lets users log in on the console, one after the other. The first session after the start is
 * that of the user in /etc/autologin, who does not have to type a password. Before it, this runs
 * the command that the kernel was given with init=. Processes whose parent is gone become
 * children of this one, which waits for them too.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <version.h>

/* Internal libc syscall wrapper */
extern ssize_t sys_get_init_cmd(char *buf, size_t len);

#define SHELL           "/bin/sh"
#define LOGIN           "/bin/login"
#define AUTOLOGIN_FILE  "/etc/autologin"
#define CONSOLE         "/dev/console"
#define COMMAND_MAX     4096
#define CANNOT_START    127

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;

    fputs(FR_INIT_NAME ": ", stdout);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

/* Run a program in a session of its own, with the console as its terminal, and wait for it.
 * Returns what waitpid() says about it. */
static int run(const char *path, char *const argv[])
{
    int status;
    pid_t pid = fork(), ended;

    if (pid < 0) {
        say("cannot start a process: %s", strerror(errno));
        return CANNOT_START << 8;
    }
    if (pid == 0) {
        signal(SIGHUP, SIG_DFL);
        setsid();
        ioctl(STDIN_FILENO, TIOCSCTTY, 0);
        execve(path, argv, environ);
        say("%s: %s", path, strerror(errno));
        _exit(CANNOT_START);
    }
    do
        ended = waitpid(-1, &status, 0);
    while (ended != pid && (ended > 0 || errno == EINTR));
    return status;
}

/* The command from the command line of the kernel, if there is one. */
static void run_first_command(void)
{
    char command[COMMAND_MAX];
    char *argv[] = { "sh", "-c", command, NULL };

    if (sys_get_init_cmd(command, sizeof(command)) <= 0)
        return;
    say("autorun: %s", command);
    run(SHELL, argv);
}

/* Who is logged in after the start. AUTOLOGIN= on the command line of the kernel comes first,
 * and with nothing after it, it is nobody. Returns "" for that. */
static const char *first_user(void)
{
    static char name[64];
    const char *given = getenv("AUTOLOGIN");
    FILE *file;

    if (given) {
        snprintf(name, sizeof(name), "%s", given);
        unsetenv("AUTOLOGIN");
        return name;
    }
    file = fopen(AUTOLOGIN_FILE, "re");
    if (file && !fgets(name, sizeof(name), file))
        name[0] = '\0';
    if (file)
        fclose(file);
    name[strcspn(name, " \n")] = '\0';
    return name;
}

/* One session, from login to the end of the shell. Without the root filesystem there is no
 * login, and then it is a shell alone. */
static int run_session(const char *user)
{
    char *login[] = { "login", "-p", NULL, NULL, NULL }, *shell[] = { "-sh", NULL };
    int status;

    if (*user) {
        login[2] = "-f";
        login[3] = (char *)user;
    }
    status = access(LOGIN, X_OK) == 0 ? run(LOGIN, login) : run(SHELL, shell);
    /* login has given the terminal to the user. */
    if (chown(CONSOLE, 0, 0) == 0)
        chmod(CONSOLE, 0600);
    return status;
}

int main(void)
{
    const char *user;

    umask(022);
    say("%s %s (build %s, rev %s)", FR_INIT_NAME, KERNEL_VERSION, KERNEL_BUILD_STAMP,
        KERNEL_GIT_REV);
    say("%s system bring-up -- pid %ld, page size %d bytes", FR_PROJECT_NAME, (long)getpid(),
        getpagesize());
    say("running on %s", KERNEL_VERSION_STRING);
    setenv("PATH", "/bin:/usr/bin", 0);
    setenv("TERM", "xterm-256color", 0);

    /* The console is for the sessions of the others. This would otherwise end with it. */
    signal(SIGHUP, SIG_IGN);
    ioctl(STDIN_FILENO, TIOCNOTTY);

    user = first_user();
    run_first_command();
    say("type 'help' for the command list");
    for (;;) {
        time_t started = time(NULL);
        int status = run_session(user);

        user = "";

        if (WIFSIGNALED(status))
            say("the session ended with signal %d", WTERMSIG(status));
        /* One that cannot work must not use all of the processor. */
        if (status && time(NULL) - started < 2)
            sleep(2);
    }
}
