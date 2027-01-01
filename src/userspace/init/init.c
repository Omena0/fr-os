/*
 * init.c - Fr Init, PID 1, the system bring-up and a small shell.
 *
 * Fr Init is the first process. It announces the system, then reads command
 * lines from stdin and runs them. The builtins are the commands that act on the
 * shell itself: "cd", "exit", "jobs", "fg" and "bg". Everything else is an
 * ordinary program in /bin, so installing a file there is all it takes to add a
 * command. The line editor lives in lineedit.c, job control in jobs.c.
 *
 * The parser is deliberately small: whitespace separates words, single and
 * double quotes group them, and a backslash quotes the next character. An
 * unquoted & ends a command and runs it in the background. Expansion, globbing,
 * redirection and pipelines are not implemented yet.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <version.h>
#include "jobs.h"
#include "lineedit.h"

/* Internal libc syscall wrapper */
extern int sys_shutdown(int fn);
extern ssize_t sys_get_init_cmd(char *buf, size_t len);

#define TAG FR_INIT_NAME ": "
#define PROMPT FR_INIT_NAME "> "
#define MAX_LINE 4096
#define MAX_WORDS (MAX_LINE / 2)

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;

    fputs(TAG, stdout);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

/*
 * Split a line into words in place. Quotes are removed; a backslash quotes the
 * next character. A quote that is never closed ends the word at the end of the
 * line rather than being an error, which is what a shell prompt does when the
 * user is still typing.
 *
 * An unquoted & ends the command and sets *background. *rest is where the next
 * command starts, or the end of the line.
 */
static int split_words(char *line, char **argv, int max, bool *background,
                       char **rest)
{
    int argc = 0;
    char *out = line;
    char *p = line;

    *background = false;
    while (*p && !*background && argc < max - 1) {
        char quote = 0;
        char *word;

        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (*p == '&') {
            *background = true;
            p++;
            break;
        }

        word = out;
        while (*p) {
            if (!quote && (*p == ' ' || *p == '\t'))
                break;
            if (!quote && *p == '&') {
                *background = true;
                break;
            }
            if (!quote && (*p == '\'' || *p == '"')) {
                quote = *p++;
                continue;
            }
            if (quote && *p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (*p == '\\' && p[1]) {
                p++;
                *out++ = *p++;
                continue;
            }
            *out++ = *p++;
        }
        /* Consume the separator before writing the terminator: p points at
         * the space, and the terminator is written at out, which is at or
         * before p. Terminating first would end the line at the first space
         * and every later word would disappear. */
        if (*p)
            p++;
        *out++ = '\0';
        argv[argc++] = word;
    }
    argv[argc] = NULL;
    *rest = p;
    return argc;
}

/* Returns nonzero when the shell should exit. */
static int dispatch(int argc, char **argv, bool background)
{
    if (argc == 0)
        return 0;

    if (strcmp(argv[0], "exit") == 0) {
        say("exit: shutting down.");
        sys_shutdown(0);
        return 1;
    }

    /*
     * cd has to be a builtin: an external process can change only its own
     * working directory, not the shell's. Everything else is a program.
     */
    if (strcmp(argv[0], "cd") == 0) {
        const char *dir = argc > 1 ? argv[1] : "/";

        if (chdir(dir) < 0)
            say("cd: %s: %s", dir, strerror(errno));
        return 0;
    }

    if (strcmp(argv[0], "jobs") == 0)
        jobs_list();
    else if (strcmp(argv[0], "fg") == 0)
        job_foreground(argv[1]);
    else if (strcmp(argv[0], "bg") == 0)
        job_background(argv[1]);
    else
        job_run(argv, background);
    return 0;
}

/* Run every command on a line. Returns nonzero when the shell should exit. */
static int run_line(char *line)
{
    while (*line) {
        char *argv[MAX_WORDS];
        bool background;
        int argc = split_words(line, argv, MAX_WORDS, &background, &line);

        if (dispatch(argc, argv, background))
            return 1;
    }
    return 0;
}

/* Run the startup command from the kernel command line (init=CMD), if any. */
static void run_autorun(void)
{
    char line[MAX_LINE];

    if (sys_get_init_cmd(line, sizeof(line)) > 0) {
        say("autorun: %s", line);
        run_line(line);
    }
}

int main(void)
{
    char line[MAX_LINE];

    printf("%s%s %s (build %s, rev %s)\n", TAG, FR_INIT_NAME,
           KERNEL_VERSION, KERNEL_BUILD_STAMP, KERNEL_GIT_REV);
    printf("%s%s %s -- pid %ld, page size %d bytes\n", TAG,
           FR_PROJECT_NAME, "system bring-up", (long)getpid(),
           getpagesize());
    printf("%srunning on %s\n", TAG, KERNEL_VERSION_STRING);
    printf("%stype 'help' for the command list, EOF to stop\n", TAG);
    fflush(stdout);

    /*
     * PATH is what the commands are found on. The kernel passes no
     * environment, so this is the default the shell installs. A caller that
     * did provide PATH keeps it.
     */
    setenv("PATH", "/bin:/usr/bin", 0);

    jobs_init();
    run_autorun();

    do {
        jobs_reap();
        if (line_edit(PROMPT, line, sizeof(line)) < 0)
            break;
    } while (!run_line(line));

    fflush(stdout);
    printf("%sstdin closed, init exiting\n", TAG);
    return 0;
}
