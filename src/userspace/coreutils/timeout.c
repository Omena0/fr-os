/*
 * timeout.c - end a command that takes too long.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *kill_after;

static const struct arg_option options[] = {
    ARG_STRING('k', "kill-after", &kill_after, "TIME", "then wait so long, and kill it"),
    ARG_END
};

static const struct arg_program program = {
    .name = "timeout", .operands = "time command [argument...]",
    .summary = "Run a command, and end it after a time such as 5, 0.5 or 2m.\n"
               "The exit status is then 124, and otherwise that of the command.",
    .options = options, .command = true, .min = 2, .failure = 125,
};

/* Returns false if the command is still running after that time. */
static bool wait_for(const sigset_t *child, const struct timespec *time, pid_t pid, int *status)
{
    struct timespec now, end;

    clock_gettime(CLOCK_MONOTONIC, &end);
    end.tv_sec += time->tv_sec;
    end.tv_nsec += time->tv_nsec;
    for (;;) {
        struct timespec left;

        if (waitpid(pid, status, WNOHANG) == pid)
            return true;
        clock_gettime(CLOCK_MONOTONIC, &now);
        left.tv_sec = end.tv_sec - now.tv_sec;
        left.tv_nsec = end.tv_nsec - now.tv_nsec;
        for (; left.tv_nsec < 0; left.tv_sec--)
            left.tv_nsec += 1000000000;
        for (; left.tv_nsec >= 1000000000; left.tv_sec++)
            left.tv_nsec -= 1000000000;
        if (left.tv_sec < 0)
            return false;
        sigtimedwait(child, NULL, &left);
    }
}

int main(int argc, char **argv)
{
    struct timespec limit, more = { 0 };
    bool in_time = true;
    sigset_t child, before;
    int status;
    pid_t pid;

    args_parse(&program, argc, &argv);
    if (!cu_parse_duration(argv[0], &limit))
        args_fail(&program, "%s is not a time", argv[0]);
    if (kill_after && !cu_parse_duration(kill_after, &more))
        args_fail(&program, "%s is not a time", kill_after);
    sigemptyset(&child);
    sigaddset(&child, SIGCHLD);
    sigprocmask(SIG_BLOCK, &child, &before);
    pid = fork();
    if (pid == 0) {
        sigprocmask(SIG_SETMASK, &before, NULL);
        execvp(argv[1], argv + 1);
        cu_perror("timeout", argv[1]);
        _exit(errno == ENOENT ? 127 : 126);
    }
    if (pid < 0) {
        cu_perror("timeout", "fork");
        return 125;
    }
    /* No time at all means no limit. */
    if ((limit.tv_sec || limit.tv_nsec) && !wait_for(&child, &limit, pid, &status)) {
        in_time = false;
        kill(pid, SIGTERM);
        kill(pid, SIGCONT);
        if (kill_after && !wait_for(&child, &more, pid, &status)) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return 128 + SIGKILL;
        }
        if (kill_after)
            return 124;
    } else if (limit.tv_sec || limit.tv_nsec) {
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    if (!in_time)
        return 124;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
