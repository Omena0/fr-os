/*
 * limits.c - the builtin ulimit: how much the shell and its programs may use.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "sh.h"

#define PIPE_SIZE (-1)          /* no limit, but ulimit shows it */

static const struct limit {
    char option;
    int resource;
    unsigned unit;              /* in bytes, or 1 */
    const char *name, *unit_name;
} limits[] = {
    { 'R', RLIMIT_RTTIME, 1, "real-time non-blocking time", "microseconds" },
    { 'c', RLIMIT_CORE, 1024, "core file size", "blocks" },
    { 'd', RLIMIT_DATA, 1024, "data seg size", "kbytes" },
    { 'e', RLIMIT_NICE, 1, "scheduling priority", NULL },
    { 'f', RLIMIT_FSIZE, 1024, "file size", "blocks" },
    { 'i', RLIMIT_SIGPENDING, 1, "pending signals", NULL },
    { 'l', RLIMIT_MEMLOCK, 1024, "max locked memory", "kbytes" },
    { 'm', RLIMIT_RSS, 1024, "max memory size", "kbytes" },
    { 'n', RLIMIT_NOFILE, 1, "open files", NULL },
    { 'p', PIPE_SIZE, 512, "pipe size", "512 bytes" },
    { 'q', RLIMIT_MSGQUEUE, 1, "POSIX message queues", "bytes" },
    { 'r', RLIMIT_RTPRIO, 1, "real-time priority", NULL },
    { 's', RLIMIT_STACK, 1024, "stack size", "kbytes" },
    { 't', RLIMIT_CPU, 1, "cpu time", "seconds" },
    { 'u', RLIMIT_NPROC, 1, "max user processes", NULL },
    { 'v', RLIMIT_AS, 1024, "virtual memory", "kbytes" },
    { 'x', RLIMIT_LOCKS, 1, "file locks", NULL },
};
#define LIMITS (sizeof(limits) / sizeof(limits[0]))

static const struct limit *find(char option)
{
    for (size_t i = 0; i < LIMITS; i++)
        if (limits[i].option == option)
            return &limits[i];
    return NULL;
}

static void show(const struct limit *l, bool hard, bool with_name)
{
    struct rlimit now = { PIPE_BUF, PIPE_BUF };
    rlim_t value;
    char unit[40];

    if (l->resource != PIPE_SIZE)
        getrlimit(l->resource, &now);
    value = hard ? now.rlim_max : now.rlim_cur;
    if (with_name) {
        snprintf(unit, sizeof(unit), l->unit_name ? "(%s, -%c) " : "(%s-%c) ",
                 l->unit_name ? l->unit_name : "", l->option);
        printf("%-20s %20s", l->name, unit);
    }
    if (value == RLIM_INFINITY)
        puts("unlimited");
    else
        printf("%llu\n", (unsigned long long)(value / l->unit));
}

/* What the text says for a limit, in its own units. */
static bool parse_value(const char *text, const struct limit *l, const struct rlimit *now,
                        rlim_t *value)
{
    char *end;

    if (!strcmp(text, "unlimited")) {
        *value = RLIM_INFINITY;
    } else if (!strcmp(text, "hard")) {
        *value = now->rlim_max;
    } else if (!strcmp(text, "soft")) {
        *value = now->rlim_cur;
    } else {
        errno = 0;
        *value = strtoull(text, &end, 10);
        if (!isdigit((unsigned char)*text) || *end || errno ||
            __builtin_mul_overflow(*value, l->unit, value))
            return false;
    }
    return true;
}

static int change(const struct limit *l, const char *text, bool soft, bool hard)
{
    struct rlimit limit;
    rlim_t value;

    if (l->resource == PIPE_SIZE) {
        complain("ulimit: %s: cannot modify limit: %s", l->name, strerror(EINVAL));
        return 1;
    }
    getrlimit(l->resource, &limit);
    if (!parse_value(text, l, &limit, &value)) {
        complain("ulimit: %s: invalid number", text);
        return 1;
    }
    if (soft)
        limit.rlim_cur = value;
    if (hard)
        limit.rlim_max = value;
    if (setrlimit(l->resource, &limit) == 0)
        return 0;
    complain("ulimit: %s: cannot modify limit: %s", l->name, strerror(errno));
    return 1;
}

/* ulimit [-HS] [-a] [-LIMIT [VALUE]]... Without a limit, it is about the size of files. */
int builtin_ulimit(int argc, char **argv)
{
    struct { const struct limit *limit; const char *value; } asked[LIMITS * 2];
    bool soft = false, hard = false, all = false;
    size_t count = 0;
    int i = 1;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *option = argv[i] + 1; *option; option++) {
            const struct limit *l = find(*option);

            if (*option == 'H') {
                hard = true;
            } else if (*option == 'S') {
                soft = true;
            } else if (*option == 'a') {
                all = true;
            } else if (l && count < LIMITS * 2) {
                /* The value is the rest of the word, or the next one if that is no option. */
                const char *value = option[1] ? option + 1 : argv[i + 1];

                if (!option[1] && value && value[0] == '-')
                    value = NULL;
                i += value && !option[1];
                asked[count].limit = l;
                asked[count++].value = value;
                break;
            } else {
                complain("ulimit: -%c: invalid option", *option);
                return 2;
            }
        }
    }
    if (all) {
        for (size_t k = 0; k < LIMITS; k++)
            show(&limits[k], hard && !soft, true);
        return 0;
    }
    if (!count) {
        asked[count].limit = find('f');
        asked[count++].value = i < argc ? argv[i] : NULL;
    }
    for (size_t k = 0; k < count; k++) {
        if (!asked[k].value)
            show(asked[k].limit, hard && !soft, count > 1);
        else if (change(asked[k].limit, asked[k].value, soft || !hard, hard || !soft))
            return 1;
    }
    return 0;
}
