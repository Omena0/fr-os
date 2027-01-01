/*
 * jobs.c - job control for the shell.
 *
 * Every program runs in a process group of its own. The terminal has one
 * foreground group, which gets ^C and ^Z; the shell puts a program there while
 * it waits for it and takes the terminal back afterwards. Programs start with
 * the usual line-at-a-time terminal mode. The shell's own mode is raw, and it is
 * restored after every program, so one that is killed cannot leave the prompt
 * without echo or in the wrong mode.
 */
#include <errno.h>
#include <fcntl.h>
#include <kbd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "jobs.h"

#define MAX_JOBS    16
#define COMMAND_MAX 64

struct job {
    pid_t pid;                  /* also the process group; 0 = free slot */
    bool stopped;
    bool background;            /* not being waited for */
    struct termios term;        /* its terminal mode while it is stopped */
    char command[COMMAND_MAX];
};

/* Job number n is jobs[n - 1]. */
static struct job jobs[MAX_JOBS];

static pid_t shell_pgrp;
static struct termios shell_term;
static struct termios program_term;

/* The signals the shell itself must survive. A program gets them back. */
static const int shell_ignores[] = { SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU };

static void set_shell_signals(sighandler_t handler)
{
    for (size_t i = 0; i < sizeof(shell_ignores) / sizeof(*shell_ignores); i++)
        signal(shell_ignores[i], handler);
}

void jobs_init(void)
{
    set_shell_signals(SIG_IGN);
    shell_pgrp = getpgrp();
    tcsetpgrp(0, shell_pgrp);

    /* The terminal starts with the settings that programs expect. */
    tcgetattr(0, &program_term);
    shell_term = program_term;
    cfmakeraw(&shell_term);
    shell_term.c_oflag = program_term.c_oflag;
    tcsetattr(0, TCSANOW, &shell_term);
}

static struct job *job_add(pid_t pid, char **argv, bool background)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *j = &jobs[i];
        size_t used = 0;

        if (j->pid)
            continue;
        *j = (struct job){ .pid = pid, .background = background,
                           .term = program_term };
        for (char **arg = argv; *arg && used < sizeof(j->command); arg++)
            used += (size_t)snprintf(j->command + used, sizeof(j->command) - used,
                                     "%s%s", used ? " " : "", *arg);
        return j;
    }
    return NULL;
}

static struct job *job_find(pid_t pid)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].pid == pid)
            return &jobs[i];
    return NULL;
}

static void job_print(const struct job *j, const char *state)
{
    printf("[%d] %-10s %s\n", (int)(j - jobs) + 1, state, j->command);
}

/* Record what waitpid() reported about a job, and tell the user what they
 * cannot see for themselves. */
static void job_update(struct job *j, int status)
{
    if (WIFSTOPPED(status)) {
        j->stopped = true;
        j->background = true;
        putchar('\n');
        job_print(j, "Stopped");
        return;
    }
    if (WIFCONTINUED(status)) {
        j->stopped = false;
        return;
    }
    if (WIFSIGNALED(status)) {
        /* The user typed ^C, so a new line is enough. */
        if (WTERMSIG(status) == SIGINT && !j->background)
            putchar('\n');
        else
            printf("%s: killed by signal %d\n", j->command, WTERMSIG(status));
    } else if (j->background) {
        job_print(j, "Done");
    }
    j->pid = 0;
}

/* Take the terminal back from a program and undo what it may have changed. */
static void terminal_reclaim(void)
{
    int fl = fcntl(0, F_GETFL, 0);

    tcsetpgrp(0, shell_pgrp);
    tcsetattr(0, TCSADRAIN, &shell_term);
    if (fl >= 0)
        fcntl(0, F_SETFL, fl & ~O_NONBLOCK);
    kbd_typematic(KBD_TYPEMATIC_DEFAULT);
}

/* Wait until the foreground job exits or stops. */
static void job_wait(struct job *j)
{
    int status = 0;
    pid_t got;

    do {
        got = waitpid(j->pid, &status, WUNTRACED);
    } while (got < 0 && errno == EINTR);

    if (got == j->pid && WIFSTOPPED(status))
        tcgetattr(0, &j->term);
    terminal_reclaim();
    if (got == j->pid)
        job_update(j, status);
    else
        j->pid = 0;
}

void job_run(char **argv, bool background)
{
    struct job *j;
    pid_t pid;

    /* Whatever is still buffered would be printed by the child as well. */
    fflush(stdout);

    /* Before the program exists: it may choose a mode of its own before this
     * process runs again, and that one has to stay. */
    if (!background)
        tcsetattr(0, TCSADRAIN, &program_term);
    pid = fork();
    if (pid < 0) {
        int err = errno;

        terminal_reclaim();
        printf("%s: %s\n", argv[0], strerror(err));
        return;
    }

    /* First, or a ^C typed between here and exec would be ignored. SIGTTOU
     * stays ignored until the child has the terminal. */
    if (pid == 0) {
        set_shell_signals(SIG_DFL);
        signal(SIGTTOU, SIG_IGN);
    }

    /* Parent and child both do this, so that it is done before either goes on. */
    setpgid(pid, pid ? pid : getpid());
    if (!background)
        tcsetpgrp(0, pid ? pid : getpid());

    if (pid == 0) {
        signal(SIGTTOU, SIG_DFL);
        execvp(argv[0], argv);
        fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }

    j = job_add(pid, argv, background);
    if (!j) {
        printf("%s: too many jobs, waiting for this one\n", argv[0]);
        waitpid(pid, NULL, 0);
        terminal_reclaim();
    } else if (background) {
        printf("[%d] %d\n", (int)(j - jobs) + 1, (int)pid);
    } else {
        job_wait(j);
    }
}

void jobs_reap(void)
{
    int status;
    pid_t pid;

    /* As PID 1 the shell also inherits orphans, which are not jobs. */
    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        struct job *j = job_find(pid);

        if (j)
            job_update(j, status);
    }
}

void jobs_list(void)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].pid)
            job_print(&jobs[i], jobs[i].stopped ? "Stopped" : "Running");
}

static struct job *job_pick(const char *builtin, const char *which)
{
    if (which) {
        int n = atoi(*which == '%' ? which + 1 : which);

        if (n >= 1 && n <= MAX_JOBS && jobs[n - 1].pid)
            return &jobs[n - 1];
    } else {
        for (int i = MAX_JOBS; i-- > 0;)
            if (jobs[i].pid)
                return &jobs[i];
    }
    printf("%s: %s: no such job\n", builtin, which ? which : "current");
    return NULL;
}

void job_foreground(const char *which)
{
    struct job *j = job_pick("fg", which);

    if (!j)
        return;
    puts(j->command);
    j->background = false;
    j->stopped = false;
    tcsetpgrp(0, j->pid);
    tcsetattr(0, TCSADRAIN, &j->term);
    kill(-j->pid, SIGCONT);
    job_wait(j);
}

void job_background(const char *which)
{
    struct job *j = job_pick("bg", which);

    if (!j)
        return;
    j->stopped = false;
    job_print(j, "Running");
    kill(-j->pid, SIGCONT);
}
