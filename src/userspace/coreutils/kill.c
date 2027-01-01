/*
 * kill.c - send a signal to processes.
 */
#include "util.h"
#include <ctype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

/* Without args.h, since -9 and -TERM are signals and -5 as an operand is a group. */
static const struct { const char *name; int number; } names[] = {
    { "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT }, { "ILL", SIGILL },
    { "TRAP", SIGTRAP }, { "ABRT", SIGABRT }, { "BUS", SIGBUS }, { "FPE", SIGFPE },
    { "KILL", SIGKILL }, { "USR1", SIGUSR1 }, { "SEGV", SIGSEGV }, { "USR2", SIGUSR2 },
    { "PIPE", SIGPIPE }, { "ALRM", SIGALRM }, { "TERM", SIGTERM }, { "CHLD", SIGCHLD },
    { "CONT", SIGCONT }, { "STOP", SIGSTOP }, { "TSTP", SIGTSTP }, { "TTIN", SIGTTIN },
    { "TTOU", SIGTTOU },
};

#define COUNT (sizeof(names) / sizeof(*names))

static int usage(FILE *to)
{
    fputs("usage: kill [-signal | -s signal] process...\n"
          "       kill -l [number]\n"
          "Send a signal to processes, TERM if there is none. A number below 0 is a group.\n", to);
    return to == stdout ? 0 : 2;
}

static int parse_signal(const char *text)
{
    char *end;
    long n = strtol(text, &end, 10);

    if (isdigit((unsigned char)*text))
        return *end || n >= NSIG ? -1 : (int)n;
    if (!strncasecmp(text, "SIG", 3))
        text += 3;
    for (size_t i = 0; i < COUNT; i++)
        if (!strcasecmp(text, names[i].name))
            return names[i].number;
    return -1;
}

static int list(const char *which)
{
    int number = which ? atoi(which) & 127 : 0;         /* also what the shell has in $? */

    for (size_t i = 0; i < COUNT; i++)
        if (!which)
            printf("%2d %s\n", names[i].number, names[i].name);
        else if (names[i].number == number)
            return puts(names[i].name), 0;
    if (which)
        fprintf(stderr, "kill: there is no signal %s\n", which);
    return which != NULL;
}

int main(int argc, char **argv)
{
    int sig = SIGTERM, i = 1, status = 0;

    if (argc > 1 && !strcmp(argv[1], "--help"))
        return usage(stdout);
    if (argc > 1 && !strcmp(argv[1], "-l"))
        return list(argv[2]);
    if (argc > 1 && argv[1][0] == '-' && strcmp(argv[1], "--")) {
        const char *name = argv[1] + 1;

        if (!strcmp(name, "s")) {
            if (argc < 3)
                return usage(stderr);
            name = argv[i = 2];
        }
        i++;
        sig = parse_signal(name);
        if (sig < 0) {
            fprintf(stderr, "kill: there is no signal %s\n", name);
            return 1;
        }
    }
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (i >= argc)
        return usage(stderr);
    for (; i < argc; i++) {
        char *end;
        long pid = strtol(argv[i], &end, 10);

        if (end == argv[i] || *end) {
            fprintf(stderr, "kill: %s is not a process\n", argv[i]);
            status = 1;
        } else if (kill((pid_t)pid, sig) < 0) {
            cu_perror("kill", argv[i]);
            status = 1;
        }
    }
    return status;
}
