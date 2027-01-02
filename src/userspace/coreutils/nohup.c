/*
 * nohup.c - run a command that goes on after the terminal is gone.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#define OUTPUT "nohup.out"

static const struct arg_program program = {
    .name = "nohup", .operands = "command [argument...]",
    .summary = "Run a command that goes on after you log out.\n"
               "What it prints goes to " OUTPUT " if that would be the terminal.",
    .command = true, .min = 1, .failure = 125,
};

int main(int argc, char **argv)
{
    bool redirect;

    args_parse(&program, argc, &argv);
    redirect = isatty(STDOUT_FILENO);
    if (redirect) {
        int fd = open(OUTPUT, O_WRONLY | O_CREAT | O_APPEND, 0600);

        if (fd < 0) {
            cu_perror("nohup", OUTPUT);
            return 125;
        }
        fprintf(stderr, "nohup: the output goes to %s\n", OUTPUT);
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
    if (isatty(STDIN_FILENO)) {
        int fd = open("/dev/null", O_RDONLY);

        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    signal(SIGHUP, SIG_IGN);
    if (isatty(STDERR_FILENO)) {
        /* Until the command runs, errors are for who started it. */
        int saved = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);

        dup2(STDOUT_FILENO, STDERR_FILENO);
        execvp(argv[0], argv);
        dup2(saved, STDERR_FILENO);
    } else {
        execvp(argv[0], argv);
    }
    cu_perror("nohup", argv[0]);
    return errno == ENOENT ? 127 : 126;
}
