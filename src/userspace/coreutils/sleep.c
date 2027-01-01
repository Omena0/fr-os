/*
 * sleep.c - wait.
 */
#include "util.h"
#include <args.h>
#include <errno.h>

static const struct arg_program program = {
    .name = "sleep", .operands = "time...",
    .summary = "Wait, for a time such as 2, 0.5, 3m, 1h or 1d. Several are added.",
    .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    struct timespec left = { 0 }, one;

    for (int i = 0; i < count; i++) {
        if (!cu_parse_duration(argv[i], &one))
            args_fail(&program, "%s is not a time", argv[i]);
        left.tv_sec += one.tv_sec;
        left.tv_nsec += one.tv_nsec;
        if (left.tv_nsec >= 1000000000) {
            left.tv_nsec -= 1000000000;
            left.tv_sec++;
        }
    }
    while (nanosleep(&left, &left) < 0)
        if (errno != EINTR) {
            cu_perror("sleep", NULL);
            return 1;
        }
    return 0;
}
