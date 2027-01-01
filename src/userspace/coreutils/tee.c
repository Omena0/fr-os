/*
 * tee.c - write what comes in to files, and also print it.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

static bool append, ignore_interrupt;

static const struct arg_option options[] = {
    ARG_FLAG('a', "append", &append, "add to the files, and keep what is in them"),
    ARG_FLAG('i', "ignore-interrupts", &ignore_interrupt, "^C does not end it"),
    ARG_END
};

static const struct arg_program program = {
    .name = "tee", .operands = "[file...]",
    .summary = "Write standard input to files, and also print it.",
    .options = options, .failure = 1,
};

static bool write_all(int fd, const char *buf, size_t size)
{
    while (size) {
        ssize_t n = write(fd, buf, size);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        buf += n;
        size -= (size_t)n;
    }
    return true;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;
    int *fds = cu_allocate((size_t)(count + 1) * sizeof(*fds));
    char buf[4096];
    ssize_t n;

    if (ignore_interrupt)
        signal(SIGINT, SIG_IGN);
    fds[count] = STDOUT_FILENO;
    for (int i = 0; i < count; i++) {
        fds[i] = open(argv[i], O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
        if (fds[i] < 0) {
            cu_perror("tee", argv[i]);
            status = 1;
        }
    }
    while ((n = read(STDIN_FILENO, buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR)
                continue;
            cu_perror("tee", "standard input");
            return 1;
        }
        for (int i = 0; i <= count; i++)
            if (fds[i] >= 0 && !write_all(fds[i], buf, (size_t)n)) {
                cu_perror("tee", i < count ? argv[i] : "standard output");
                fds[i] = -1;
                status = 1;
            }
    }
    return status;
}
