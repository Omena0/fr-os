/*
 * ps.c - list the processes.
 */
#include "util.h"
#include <ctype.h>
#include <dirent.h>
#include <args.h>
#include <stdlib.h>
#include <string.h>

static bool whole_line, threads;

static const struct arg_option options[] = {
    ARG_FLAG('f', "full", &whole_line, "the whole command line, and not only the name"),
    ARG_FLAG('T', "threads", &threads, "each thread"),
    ARG_END
};

static const struct arg_program program = {
    .name = "ps",
    .summary = "List the processes.",
    .options = options, .max = -1, .failure = 1,
};

/* Read a small file. Returns its length, or -1 if the process is gone. */
static long read_file(const char *dir, const char *name, char *buf, size_t size)
{
    char path[300];
    FILE *f;
    size_t n;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "r");
    if (!f)
        return -1;
    n = fread(buf, 1, size - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (long)n;
}

static void print_command(const char *dir, const char *name)
{
    char line[1024];
    long n = whole_line ? read_file(dir, "cmdline", line, sizeof(line)) : 0;

    if (n <= 0) {
        /* A thread of the kernel has no command line. */
        printf(whole_line ? "[%s]\n" : "%s\n", name);
        return;
    }
    for (long i = 0; i < n - 1; i++)
        if (!line[i])
            line[i] = ' ';
    puts(line);
}

static void print_task(const char *dir)
{
    char stat[1024], *name, *rest;
    unsigned parent, group, session;
    unsigned long long ticks, kernel_ticks, resident;
    char state;

    if (read_file(dir, "stat", stat, sizeof(stat)) < 0)
        return;
    /* The name can have blanks and parentheses in it. */
    name = strchr(stat, '(');
    rest = strrchr(stat, ')');
    if (!name || !rest)
        return;
    *rest = '\0';
    if (sscanf(rest + 1, " %c %u %u %u %*d %*d %*u %*u %*u %*u %*u %llu %llu", &state,
               &parent, &group, &session, &ticks, &kernel_ticks) != 6 ||
        sscanf(rest + 1, " %*c %*u %*u %*u %*d %*d %*u %*u %*u %*u %*u %*u %*u %*u %*u "
                         "%*d %*d %*u %*u %*u %*u %llu", &resident) != 1)
        return;
    ticks += kernel_ticks;
    printf("%5d %5u %c %7llu %3llu:%02llu.%02llu ", atoi(stat), parent, state, resident * 4,
           ticks / 6000, ticks / 100 % 60, ticks % 100);
    print_command(dir, name + 1);
}

static void for_each_number(const char *path, void (*call)(const char *dir))
{
    DIR *d = opendir(path);
    struct dirent *entry;

    if (!d) {
        cu_perror("ps", path);
        exit(1);
    }
    while ((entry = readdir(d))) {
        char dir[300];

        if (!isdigit((unsigned char)entry->d_name[0]))
            continue;
        snprintf(dir, sizeof(dir), "%s/%s", path, entry->d_name);
        call(dir);
    }
    closedir(d);
}

static void print_threads(const char *dir)
{
    char path[300];
    DIR *d;

    snprintf(path, sizeof(path), "%s/task", dir);
    d = opendir(path);          /* it can have ended by now */
    if (d) {
        closedir(d);
        for_each_number(path, print_task);
    }
}

int main(int argc, char **argv)
{
    args_parse(&program, argc, &argv);
    printf("%5s %5s S %7s %9s %s\n", "PID", "PPID", "KiB", "TIME", "COMMAND");
    for_each_number("/proc", threads ? print_threads : print_task);
    return cu_finish("ps", 0, 1);
}
