/*
 * traps.c - signals: those with a `trap`, and the ^C of the user.
 *
 * A handler only notes that the signal came. The commands run later, between two others.
 */
#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh.h"

#define SIGNALS 32

static const char *const names[SIGNALS] = {
    "EXIT", "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT", "BUS", "FPE", "KILL", "USR1", "SEGV",
    "USR2", "PIPE", "ALRM", "TERM", "STKFLT", "CHLD", "CONT", "STOP", "TSTP", "TTIN", "TTOU",
    "URG", "XCPU", "XFSZ", "VTALRM", "PROF", "WINCH", "IO", "PWR", "SYS",
};

static char *commands[SIGNALS];         /* "" means that the signal is ignored */
static volatile sig_atomic_t came[SIGNALS], any;
static volatile sig_atomic_t interrupt;

static void note(int signal)
{
    came[signal] = 1;
    any = 1;
}

static void note_interrupt(int signal)
{
    interrupt = 1;
    if (commands[signal])
        note(signal);
}

static void set_handler(int signal, sighandler_t handler)
{
    /* Without SA_RESTART, as a `wait` or `read` has to end. */
    struct sigaction action = { .sa_handler = handler };

    sigaction(signal, &action, NULL);
}

/* What a signal does when there is no trap for it. */
static void set_default(int signal)
{
    sighandler_t handler = SIG_DFL;

    if (shell.interactive) {
        if (signal == SIGINT)
            handler = note_interrupt;
        else if (signal == SIGQUIT || signal == SIGTERM || signal == SIGTSTP ||
                 signal == SIGTTIN || signal == SIGTTOU)
            handler = SIG_IGN;
    }
    set_handler(signal, handler);
}

void traps_init(void)
{
    static const int signals[] = { SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU };

    if (shell.interactive)
        for (size_t i = 0; i < sizeof(signals) / sizeof(*signals); i++)
            set_default(signals[i]);
}

/* Programs start with the signals that nobody has changed, except for ignored ones. */
void traps_reset(void)
{
    bool was_interrupted = interrupt;

    shell.interactive = false;
    interrupt = 0;
    any = 0;
    for (int i = 0; i < SIGNALS; i++) {
        bool ignored = commands[i] && !*commands[i];

        came[i] = 0;
        if (ignored)
            continue;
        if (i && (commands[i] || i == SIGINT || i == SIGQUIT || i == SIGTERM || i == SIGTSTP ||
                  i == SIGTTIN || i == SIGTTOU))
            set_handler(i, SIG_DFL);
        free(commands[i]);
        commands[i] = NULL;
    }
    if (was_interrupted)        /* it came while this process was made */
        raise(SIGINT);
}

bool traps_exist(void)
{
    for (int i = 0; i < SIGNALS; i++)
        if (commands[i] && *commands[i])
            return true;
    return false;
}

static void run_trap(int signal)
{
    int status = shell.status;
    enum unwind unwind = shell.unwind;
    char *command = xstrdup(commands[signal]);

    shell.unwind = UNWIND_NONE;
    run_string(command);
    free(command);              /* the trap may have set another one */
    if (shell.unwind != UNWIND_EXIT) {
        shell.status = status;
        shell.unwind = unwind;
    }
}

void traps_run(void)
{
    if (!any)
        return;
    any = 0;
    for (int i = 1; i < SIGNALS; i++) {
        if (!came[i])
            continue;
        came[i] = 0;
        if (commands[i] && *commands[i])
            run_trap(i);
    }
}

void traps_exit(void)
{
    char *command = commands[0];
    int status = shell.status;

    if (!command)
        return;
    commands[0] = NULL;
    shell.unwind = UNWIND_NONE;
    run_string(command);
    free(command);
    if (shell.unwind != UNWIND_EXIT)    /* it may choose another one */
        shell.status = status;
}

bool interrupted(void)
{
    return interrupt;
}

void interrupt_clear(void)
{
    interrupt = 0;
}

int signal_number(const char *name)
{
    if (isdigit((unsigned char)*name)) {
        int number = atoi(name);

        return number <= SIGRTMAX ? number : -1;
    }
    if (!strncasecmp(name, "SIG", 3))
        name += 3;
    for (int i = 0; i < SIGNALS; i++)
        if (!strcasecmp(name, names[i]))
            return i;
    return -1;
}

const char *signal_name(int number)
{
    return number > 0 && number < SIGNALS ? names[number] : NULL;
}

int builtin_trap(int argc, char **argv)
{
    int first = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1, result = 0;
    const char *command;

    if (first >= argc || !strcmp(argv[first], "-p")) {
        for (int i = 0; i < SIGNALS; i++) {
            struct text text = { 0 };

            if (!commands[i])
                continue;
            quote(&text, commands[i]);
            printf("trap -- %s %s\n", text.s, names[i]);
            text_free(&text);
        }
        return 0;
    }
    command = argv[first];
    if (!strcmp(command, "-") || (isdigit((unsigned char)*command) && first + 1 == argc))
        command = NULL;
    for (int i = command || !strcmp(argv[first], "-") ? first + 1 : first; i < argc; i++) {
        int signal = signal_number(argv[i]);

        if (signal < 0 || signal >= SIGNALS) {
            complain("trap: %s: no such signal", argv[i]);
            result = 1;
            continue;
        }
        free(commands[signal]);
        commands[signal] = command ? xstrdup(command) : NULL;
        if (!signal)
            continue;
        if (!command)
            set_default(signal);
        else if (!*command)
            set_handler(signal, SIG_IGN);
        else
            set_handler(signal, signal == SIGINT && shell.interactive ? note_interrupt : note);
    }
    return result;
}
