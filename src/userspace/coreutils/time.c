/*
 * time.c - how long a command takes.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct arg_program program = {
    .name = "time", .operands = "command [argument...]",
    .summary = "Run a command, and print how long it took, and how much of that on the processor.",
    .command = true, .min = 1, .failure = 125,
};

static void print(const char *name, long seconds, long microseconds)
{
    fprintf(stderr, "%s %ld.%03ld\n", name, seconds, microseconds / 1000);
}

int main(int argc, char **argv)
{
    struct timeval start, end;
    struct rusage used;
    int status;
    pid_t pid;

    args_parse(&program, argc, &argv);
    gettimeofday(&start, NULL);
    pid = fork();
    if (pid == 0) {
        execvp(argv[0], argv);
        cu_perror("time", argv[0]);
        _exit(errno == ENOENT ? 127 : 126);
    }
    if (pid < 0) {
        cu_perror("time", "fork");
        return 125;
    }
    /* ^C is for the command, and the time until then is still of interest. */
    signal(SIGINT, SIG_IGN);
    while (wait4(pid, &status, 0, &used) < 0 && errno == EINTR)
        ;
    gettimeofday(&end, NULL);
    timersub(&end, &start, &end);
    print("real", end.tv_sec, end.tv_usec);
    print("user", used.ru_utime.tv_sec, used.ru_utime.tv_usec);
    print("sys", used.ru_stime.tv_sec, used.ru_stime.tv_usec);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
