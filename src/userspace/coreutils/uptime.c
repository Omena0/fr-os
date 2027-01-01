/*
 * uptime.c - how long the system has been running.
 */
#include "util.h"
#include <args.h>

static bool since;

static const struct arg_option options[] = {
    ARG_FLAG('s', "since", &since, "when it was started"),
    ARG_END
};

static const struct arg_program program = {
    .name = "uptime", .summary = "Print the time, and how long the system has been running.",
    .options = options, .max = -1, .failure = 1,
};

int main(int argc, char **argv)
{
    struct timespec now, up;
    char text[32];
    struct tm tm;
    long minutes;
    time_t when;

    args_parse(&program, argc, &argv);
    if (clock_gettime(CLOCK_REALTIME, &now) < 0 || clock_gettime(CLOCK_BOOTTIME, &up) < 0) {
        cu_perror("uptime", NULL);
        return 1;
    }
    when = since ? now.tv_sec - up.tv_sec : now.tv_sec;
    localtime_r(&when, &tm);
    strftime(text, sizeof(text), since ? "%F %T" : "%T", &tm);
    if (since) {
        puts(text);
        return cu_finish("uptime", 0, 1);
    }
    minutes = (long)up.tv_sec / 60;
    printf("%s up ", text);
    if (minutes >= 24 * 60)
        printf("%ld day%s, ", minutes / (24 * 60), minutes >= 2 * 24 * 60 ? "s" : "");
    if (minutes >= 60)
        printf("%ld:%02ld\n", minutes / 60 % 24, minutes % 60);
    else
        printf("%ld min %ld s\n", minutes, (long)up.tv_sec % 60);
    return cu_finish("uptime", 0, 1);
}
